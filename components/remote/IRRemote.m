/*
 * IR Remote: the phone as a remote control, through its infrared LED (/dev/hakios-ir: include/board/ir.h, drivers/board/ir_blaster.c).
 *
 * A list of the remotes that were added; "+" shows the ones it knows (ir_codes.h), whose keys can be tried on the device before one is kept.
 * An ordinary app, in Swift's absence plain UIKit; built and packed by build.sh, installed once by "installerd own".
 */
#import <UIKit/UIKit.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "../../include/board/ir.h"
#include "ir_codes.h"

/* ---- sending -------------------------------------------------------------------------------------------- */

static atomic_int waiting;              /* codes on their way: a finger faster than the light is not queued up behind it */

static void
send_code(const struct ir_remote *remote, enum ir_key key, void (^failed)(NSString *))
{
	static dispatch_queue_t queue;
	static dispatch_once_t once;
	const uint32_t code = remote->code[key];
	const enum ir_kind kind = remote->kind;

	dispatch_once(&once, ^{
		queue = dispatch_queue_create("com.ioshyper.irremote.send", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
		    QOS_CLASS_USER_INTERACTIVE, 0));
	});
	if (code == 0 || atomic_load(&waiting) >= 2) {
		return;
	}
	atomic_fetch_add(&waiting, 1);
	dispatch_async(queue, ^{
		static struct hakios_ir_send s;         /* (the queue is serial) */
		int fd = open("/dev/hakios-ir", O_WRONLY), error = 0;
		size_t size;

		_Static_assert(IR_CODE_TIMES <= HAKIOS_IR_TIMES, "codes longer than the kernel takes");
		s.magic = HAKIOS_IR_MAGIC;
		s.carrier = ir_code_carrier(kind);
		s.count = ir_code_times(kind, code, s.times);
		size = offsetof(struct hakios_ir_send, times) + s.count * sizeof(s.times[0]);
		if (fd < 0 || write(fd, &s, size) != (ssize_t)size) {
			error = errno;
		}
		if (fd >= 0) {
			close(fd);
		}
		atomic_fetch_sub(&waiting, 1);
		if (error != 0) {
			NSString *text = error == ENOENT || error == ENXIO ? @"The infrared transmitter is not available" :
			    [NSString stringWithFormat:@"Not sent: %s", strerror(error)];

			dispatch_async(dispatch_get_main_queue(), ^{ failed(text); });
		}
	});
}

/* ---- the remotes that were added: [{ "name": what the owner calls it, "remote": ir_remotes[].name }] ---------- */

#define SAVED @"remotes"

static NSArray<NSDictionary *> *
saved_remotes(void)
{
	NSMutableArray *good = [NSMutableArray array];

	for (id one in [NSUserDefaults.standardUserDefaults arrayForKey:SAVED]) {
		if ([one isKindOfClass:NSDictionary.class] && [one[@"name"] isKindOfClass:NSString.class] && [one[@"remote"] isKindOfClass:NSString.class]) {
			[good addObject:one];
		}
	}
	return good;
}

static void
save_remotes(NSArray *remotes)
{
	[NSUserDefaults.standardUserDefaults setObject:remotes forKey:SAVED];
}

static const struct ir_remote *
remote_named(NSString *name)
{
	for (int i = 0; i < IR_REMOTES; i++) {
		if (strcmp(ir_remotes[i].name, name.UTF8String) == 0) {
			return &ir_remotes[i];
		}
	}
	return NULL;
}

static NSString *
type_of(const struct ir_remote *remote)
{
	return remote->fan ? @"Fan" : @"TV";
}

static UIImage *
type_image(const struct ir_remote *remote)
{
	return [UIImage systemImageNamed:remote->fan ? @"fan" : @"tv"] ?: [UIImage systemImageNamed:@"dot.radiowaves.right"];
}

/* ---- a remote's keys --------------------------------------------------------------------------------------- */

static const struct key_look {
	const char *symbol, *label;
	bool repeats;                   /* goes on for as long as it is held */
} key_looks[IR_KEYS] = {
	[IR_POWER] = { "power", "Power", false },
	[IR_MODE] = { "wind", "Mode", false },
	[IR_TIMER] = { "timer", "Timer", false },
	[IR_SWING] = { "arrow.left.and.right", "Swing", false },
	[IR_SOURCE] = { "rectangle.and.arrow.up.right.and.arrow.down.left", "Source", false },
	[IR_MUTE] = { "speaker.slash.fill", "Mute", false },
	[IR_VOLUME_UP] = { "plus", "Volume up", true },
	[IR_VOLUME_DOWN] = { "minus", "Volume down", true },
	[IR_CHANNEL_UP] = { "chevron.up", "Channel up", true },
	[IR_CHANNEL_DOWN] = { "chevron.down", "Channel down", true },
	[IR_UP] = { "chevron.up", "Up", true },
	[IR_DOWN] = { "chevron.down", "Down", true },
	[IR_LEFT] = { "chevron.left", "Left", true },
	[IR_RIGHT] = { "chevron.right", "Right", true },
	[IR_OK] = { NULL, "OK", false },
	[IR_BACK] = { "arrow.uturn.backward", "Back", false },
	[IR_HOME] = { "house.fill", "Home", false },
};

@interface RemoteController : UIViewController
- (instancetype)initWithRemote:(const struct ir_remote *)remote name:(NSString *)name trying:(BOOL)trying;
@end

@implementation RemoteController {
	const struct ir_remote *_remote;
	BOOL _trying;
	UILabel *_status;
	UIImpactFeedbackGenerator *_tap;
	NSTimer *_held;
	NSUInteger _told;
}

- (instancetype)initWithRemote:(const struct ir_remote *)remote name:(NSString *)name trying:(BOOL)trying
{
	if ((self = [super initWithNibName:nil bundle:nil])) {
		_remote = remote;
		_trying = trying;
		self.title = name;
	}
	return self;
}

- (void)tell:(NSString *)text
{
	const NSUInteger mine = ++_told;

	_status.text = text;
	UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, text);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
		if (self->_told == mine) {
			self->_status.text = nil;
		}
	});
}

- (void)send:(enum ir_key)key
{
	__weak RemoteController *weak = self;

	[_tap impactOccurred];
	send_code(_remote, key, ^(NSString *problem) { [weak tell:problem]; });
}

- (void)pressed:(UIButton *)button
{
	const enum ir_key key = (enum ir_key)button.tag;
	__weak RemoteController *weak = self;

	[self released];
	[self send:key];
	if (key_looks[key].repeats) {
		_held = [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(__unused NSTimer *timer) { [weak send:key]; }];
	}
}

- (void)released
{
	[_held invalidate];
	_held = nil;
}

/* a round key SIZE points wide; nothing in its place when the remote has none */
- (UIView *)key:(enum ir_key)key size:(CGFloat)size
{
	const struct key_look *look = &key_looks[key];
	UIButtonConfiguration *c = [UIButtonConfiguration grayButtonConfiguration];
	UIButton *button;

	if (_remote->code[key] == 0) {
		UIView *none = [UIView new];

		[none.widthAnchor constraintEqualToConstant:size].active = YES;
		[none.heightAnchor constraintEqualToConstant:size].active = YES;
		return none;
	}
	c.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
	c.contentInsets = NSDirectionalEdgeInsetsZero;
	c.baseForegroundColor = key == IR_POWER ? UIColor.whiteColor : UIColor.labelColor;
	c.background.backgroundColor = key == IR_POWER ? UIColor.systemRedColor : UIColor.secondarySystemGroupedBackgroundColor;
	if (look->symbol != NULL) {
		c.image = [UIImage systemImageNamed:@(look->symbol)];
		c.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration configurationWithPointSize:size * 0.34 weight:UIImageSymbolWeightMedium];
	}
	if (c.image == nil) {
		c.attributedTitle = [[NSAttributedString alloc] initWithString:@(look->label) attributes:@{
			NSFontAttributeName: [UIFont systemFontOfSize:size * 0.26 weight:UIFontWeightSemibold] }];
		c.titleLineBreakMode = NSLineBreakByTruncatingTail;
	}
	button = [UIButton buttonWithConfiguration:c primaryAction:nil];
	button.tag = key;
	button.accessibilityLabel = key == IR_POWER && _remote->fan ? @"On and speed" : @(look->label);
	button.exclusiveTouch = YES;
	[button addTarget:self action:@selector(pressed:) forControlEvents:UIControlEventTouchDown];
	[button addTarget:self action:@selector(released) forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
	[button.widthAnchor constraintEqualToConstant:size].active = YES;
	[button.heightAnchor constraintEqualToConstant:size].active = YES;
	return button;
}

static UIStackView *
stack(UILayoutConstraintAxis axis, CGFloat spacing, NSArray<UIView *> *views)
{
	UIStackView *s = [[UIStackView alloc] initWithArrangedSubviews:views];

	s.axis = axis;
	s.spacing = spacing;
	s.alignment = UIStackViewAlignmentCenter;
	return s;
}

static UILabel *
label(NSString *text)
{
	UILabel *l = [UILabel new];

	l.text = text;
	l.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	l.textColor = UIColor.secondaryLabelColor;
	l.textAlignment = NSTextAlignmentCenter;
	return l;
}

- (UIView *)labelled:(enum ir_key)key size:(CGFloat)size text:(NSString *)text
{
	return stack(UILayoutConstraintAxisVertical, 8, @[ [self key:key size:size], label(_remote->code[key] != 0 ? text : @" ") ]);
}

- (UIView *)fan
{
	return stack(UILayoutConstraintAxisVertical, 56, @[
		[self labelled:IR_POWER size:150 text:@"On / Speed"],
		stack(UILayoutConstraintAxisHorizontal, 24, @[
			[self labelled:IR_MODE size:88 text:@"Mode"], [self labelled:IR_TIMER size:88 text:@"Timer"], [self labelled:IR_SWING size:88 text:@"Swing"] ]) ]);
}

- (UIView *)television
{
	UIStackView *volume = stack(UILayoutConstraintAxisVertical, 6, @[ [self key:IR_VOLUME_UP size:68], label(@"Volume"), [self key:IR_VOLUME_DOWN size:68] ]);
	UIStackView *channel = stack(UILayoutConstraintAxisVertical, 6, @[ [self key:IR_CHANNEL_UP size:68], label(@"Channel"), [self key:IR_CHANNEL_DOWN size:68] ]);

	return stack(UILayoutConstraintAxisVertical, 26, @[
		stack(UILayoutConstraintAxisHorizontal, 40, @[
			[self labelled:IR_SOURCE size:64 text:@"Source"], [self labelled:IR_POWER size:76 text:@"Power"], [self labelled:IR_MUTE size:64 text:@"Mute"] ]),
		stack(UILayoutConstraintAxisVertical, 6, @[
			[self key:IR_UP size:68],
			stack(UILayoutConstraintAxisHorizontal, 6, @[ [self key:IR_LEFT size:68], [self key:IR_OK size:84], [self key:IR_RIGHT size:68] ]),
			[self key:IR_DOWN size:68] ]),
		stack(UILayoutConstraintAxisHorizontal, 34, @[
			volume, stack(UILayoutConstraintAxisVertical, 18, @[ [self labelled:IR_HOME size:60 text:@"Home"], [self labelled:IR_BACK size:60 text:@"Back"] ]), channel ]) ]);
}

- (void)viewDidLoad
{
	UIView *keys = _remote->fan ? [self fan] : [self television];
	UIScrollView *scroll = [UIScrollView new];
	UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
	NSLayoutConstraint *middle;

	[super viewDidLoad];
	self.view.backgroundColor = UIColor.systemGroupedBackgroundColor;
	self.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	_tap = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium];
	[_tap prepare];
	_status = label(nil);
	_status.numberOfLines = 0;
	_status.textColor = UIColor.systemRedColor;
	scroll.delaysContentTouches = NO;
	for (UIView *v in @[ scroll, _status ]) {
		v.translatesAutoresizingMaskIntoConstraints = NO;
		[self.view addSubview:v];
	}
	keys.translatesAutoresizingMaskIntoConstraints = NO;
	[scroll addSubview:keys];
	middle = [keys.centerYAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.centerYAnchor constant:-12];
	middle.priority = UILayoutPriorityDefaultLow;
	[NSLayoutConstraint activateConstraints:@[
		[scroll.topAnchor constraintEqualToAnchor:safe.topAnchor], [scroll.bottomAnchor constraintEqualToAnchor:_status.topAnchor constant:-8],
		[scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor], [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
		[keys.topAnchor constraintGreaterThanOrEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16],
		[keys.bottomAnchor constraintLessThanOrEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-16],
		[keys.centerXAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.centerXAnchor], middle,
		[scroll.contentLayoutGuide.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
		[scroll.contentLayoutGuide.heightAnchor constraintGreaterThanOrEqualToAnchor:scroll.frameLayoutGuide.heightAnchor],
		[_status.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:20], [_status.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-20],
		[_status.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
	]];
	if (_trying) {
		self.navigationItem.prompt = @"Point the phone's top edge at the device and try the keys";
		self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:@"It works" style:UIBarButtonItemStyleDone target:self
		    action:@selector(keep)];
	}
}

- (void)viewWillDisappear:(BOOL)animated
{
	[super viewWillDisappear:animated];
	[self released];
}

/* tried and found working: it gets a name and a place in the list */
- (void)keep
{
	const struct ir_remote *remote = _remote;
	UINavigationController *way = self.navigationController;
	NSString *usual = [NSString stringWithFormat:@"%s %@", remote->name, type_of(remote)];
	UIAlertController *ask = [UIAlertController alertControllerWithTitle:@"Name this remote" message:nil preferredStyle:UIAlertControllerStyleAlert];

	[ask addTextFieldWithConfigurationHandler:^(UITextField *field) {
		field.text = usual;
		field.clearButtonMode = UITextFieldViewModeAlways;
		field.autocapitalizationType = UITextAutocapitalizationTypeWords;
	}];
	[ask addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
	__weak UIAlertController *weak = ask;
	[ask addAction:[UIAlertAction actionWithTitle:@"Add" style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *a) {
		NSString *name = [weak.textFields.firstObject.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];

		name = name.length != 0 ? name : usual;
		save_remotes([saved_remotes() arrayByAddingObject:@{ @"name": name, @"remote": @(remote->name) }]);
		[way setViewControllers:@[ way.viewControllers.firstObject, [[RemoteController alloc] initWithRemote:remote name:name trying:NO] ] animated:YES];
	}]];
	[self presentViewController:ask animated:YES completion:nil];
}

@end

/* ---- the lists -------------------------------------------------------------------------------------------- */

static UITableViewCell *
row(UITableView *table, const struct ir_remote *remote, NSString *text, NSString *detail)
{
	UITableViewCell *cell = [table dequeueReusableCellWithIdentifier:@"row"] ?: [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"row"];

	cell.textLabel.text = text;
	cell.detailTextLabel.text = detail;
	cell.detailTextLabel.textColor = UIColor.secondaryLabelColor;
	cell.imageView.image = remote != NULL ? type_image(remote) : nil;
	cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
	return cell;
}

/* the remotes it knows, by what they are for */
@interface AddController : UITableViewController
@end

@implementation AddController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.title = @"Add Remote";
	self.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
}

/* the N-th remote of a section: 0 the fans, 1 the televisions; NULL past the last */
static const struct ir_remote *
known(NSInteger section, NSInteger n)
{
	for (int i = 0; i < IR_REMOTES; i++) {
		if ((ir_remotes[i].fan != 0) == (section == 0) && n-- == 0) {
			return &ir_remotes[i];
		}
	}
	return NULL;
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { return 2; }
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)section { return section == 0 ? @"Fans" : @"TVs"; }

- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)section
{
	NSInteger n = 0;

	while (known(section, n) != NULL) {
		n++;
	}
	return n;
}

- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)at
{
	const struct ir_remote *remote = known(at.section, at.row);

	return row(t, remote, @(remote->name), nil);
}

- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)at
{
	const struct ir_remote *remote = known(at.section, at.row);

	[t deselectRowAtIndexPath:at animated:YES];
	[self.navigationController pushViewController:[[RemoteController alloc] initWithRemote:remote name:@(remote->name) trying:YES] animated:YES];
}

@end

@interface ListController : UITableViewController
@end

@implementation ListController {
	NSMutableArray<NSDictionary *> *_remotes;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.title = @"Remotes";
	self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAdd target:self action:@selector(add)];
}

- (void)empty
{
	UILabel *l = _remotes.count == 0 ? label(@"No remotes yet.\nTap + to add one.") : nil;

	l.numberOfLines = 0;
	l.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
	self.tableView.backgroundView = l;
	self.navigationItem.leftBarButtonItem = _remotes.count != 0 ? self.editButtonItem : nil;
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	_remotes = [saved_remotes() mutableCopy];
	[self.tableView reloadData];
	[self empty];
}

- (void)add
{
	[self.navigationController pushViewController:[[AddController alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
}

- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)section { return (NSInteger)_remotes.count; }

- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)at
{
	NSDictionary *one = _remotes[(NSUInteger)at.row];
	const struct ir_remote *remote = remote_named(one[@"remote"]);

	return row(t, remote, one[@"name"], remote == NULL ? @"Not known to this version" : [NSString stringWithFormat:@"%s, %@", remote->name, type_of(remote)]);
}

- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)at
{
	NSDictionary *one = _remotes[(NSUInteger)at.row];
	const struct ir_remote *remote = remote_named(one[@"remote"]);

	[t deselectRowAtIndexPath:at animated:YES];
	if (remote != NULL) {
		[self.navigationController pushViewController:[[RemoteController alloc] initWithRemote:remote name:one[@"name"] trying:NO] animated:YES];
	}
}

- (void)tableView:(UITableView *)t commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)at
{
	if (style == UITableViewCellEditingStyleDelete) {
		[_remotes removeObjectAtIndex:(NSUInteger)at.row];
		save_remotes(_remotes);
		[t deleteRowsAtIndexPaths:@[ at ] withRowAnimation:UITableViewRowAnimationAutomatic];
		if (_remotes.count == 0) {
			[self setEditing:NO animated:YES];
		}
		[self empty];
	}
}

- (void)tableView:(UITableView *)t moveRowAtIndexPath:(NSIndexPath *)from toIndexPath:(NSIndexPath *)to
{
	NSDictionary *one = _remotes[(NSUInteger)from.row];

	[_remotes removeObjectAtIndex:(NSUInteger)from.row];
	[_remotes insertObject:one atIndex:(NSUInteger)to.row];
	save_remotes(_remotes);
}

@end

/* ---- the app ----------------------------------------------------------------------------------------------- */

@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@end

@implementation SceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	UINavigationController *way = [[UINavigationController alloc] initWithRootViewController:[[ListController alloc] initWithStyle:UITableViewStyleInsetGrouped]];

	if (![scene isKindOfClass:UIWindowScene.class]) {
		return;
	}
	way.navigationBar.prefersLargeTitles = YES;
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	self.window.rootViewController = way;
	[self.window makeKeyAndVisible];
}

@end

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation AppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options
{
	return YES;
}

@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass(AppDelegate.class));
	}
}
