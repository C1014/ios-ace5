/*
 * libhakios-webconsole.dylib (DIAGNOSTIC images only: INJECT_MORE="libhakios-webconsole.dylib MobileSafari", never in a normal build):
 * what goes wrong in the pages Safari shows, on /dev/console. A script is put in front of every page: uncaught errors, rejected promises,
 * console.error / warn, WebGL contexts that are not given and shaders that do not compile or link. (libhakios-oslog in the page's own process
 * does not do: started again, it has lost its connection to Safari, and every page stays blank.)
 */
#import <Foundation/Foundation.h>
#import <WebKit/WebKit.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <unistd.h>

static void
say(NSString *text)
{
	NSString *line = [NSString stringWithFormat:@"hakios-web: %@\n", [[text substringToIndex:MIN(text.length, (NSUInteger)900)]
	    stringByReplacingOccurrencesOfString:@"\n" withString:@" / "]];
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

	if (fd >= 0) {
		(void)write(fd, line.UTF8String, strlen(line.UTF8String));
		close(fd);
	}
}

@interface HakiosWebConsole : NSObject <WKScriptMessageHandler>
@end
@implementation HakiosWebConsole
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message
{
	say([message.body isKindOfClass:[NSString class]] ? message.body : [message.body description]);
}
@end

static NSString *const script = @
"(()=>{const h=webkit.messageHandlers.hakiosweb;let n=0;const p=(k,...a)=>{if(n++>150)return;try{h.postMessage(k+' ['+location.host+'] '+a.map(x=>x&&x.stack?x+' @ '+x.stack:typeof x=='object'?JSON.stringify(x):String(x)).join(' ').slice(0,850))}catch(e){}};"
"addEventListener('error',e=>p('error',e.message||('resource '+(e.target&&(e.target.src||e.target.href))),(e.filename||'')+':'+(e.lineno||''),e.error||''),true);"
"addEventListener('unhandledrejection',e=>p('rejected',e.reason));"
"for(const k of ['error','warn']){const o=console[k];console[k]=function(...a){p('console.'+k,...a);return o.apply(this,a)}}"
"const getc=HTMLCanvasElement.prototype.getContext;"
"for(const C of [window.HTMLCanvasElement,window.OffscreenCanvas]){if(!C)continue;const g=C.prototype.getContext;C.prototype.getContext=function(k,o){let r;try{r=g.call(this,k,o)}catch(e){p('getContext threw',k,o||{},e);throw e}if(!r||/gl/.test(k))p('getContext',k,o||{},r?'given':'NOT GIVEN');return r}}"
"for(const G of [window.WebGLRenderingContext,window.WebGL2RenderingContext]){if(!G)continue;const q=G.prototype,c=q.compileShader,l=q.linkProgram;"
"q.compileShader=function(s){c.call(this,s);if(!this.getShaderParameter(s,this.COMPILE_STATUS))p('shader does not compile',this.getShaderInfoLog(s),(this.getShaderSource(s)||'').slice(0,300))};"
"q.linkProgram=function(s){l.call(this,s);if(!this.getProgramParameter(s,this.LINK_STATUS))p('program does not link',this.getProgramInfoLog(s))}}"
"addEventListener('webglcontextlost',()=>p('webgl context lost'),true);addEventListener('webglcontextcreationerror',e=>p('webgl creation error',e.statusMessage),true);"
"if(self===top){p('page',location.href,'WebAssembly '+typeof WebAssembly,'WebGL2 '+typeof WebGL2RenderingContext,'OffscreenCanvas '+typeof OffscreenCanvas,'isolated '+self.crossOriginIsolated);"
"const T=(n,k,o,w,h,f)=>{try{const c=document.createElement('canvas');c.width=w;c.height=h;const g=getc.call(c,k,o);if(!g){p('test',n,'no context');return}g.clearColor(0,1,0,1);g.clear(g.COLOR_BUFFER_BIT);const d=new Uint8Array(4);g.readPixels(1,1,1,1,g.RGBA,g.UNSIGNED_BYTE,d);let x='';if(f&&!g.isContextLost()){x=f(g)}const e=g.getError();p('test',n,g.isContextLost()?'LOST':'ok',[...d].join(),'error '+e,x);const l=g.getExtension('WEBGL_lose_context');if(l)l.loseContext()}catch(e){p('test',n,'threw',e)}};const up=(g,w,h,i,t,D)=>{g.bindTexture(g.TEXTURE_2D,g.createTexture());g.texImage2D(g.TEXTURE_2D,0,i,w,h,0,g.RGBA,t,D);g.readPixels(1,1,1,1,g.RGBA,g.UNSIGNED_BYTE,new Uint8Array(4));return 'upload '+w+'x'+h+(g.isContextLost()?' LOST':' ok')+' '+g.getError()};const bf=(g,n)=>{g.bindBuffer(g.ARRAY_BUFFER,g.createBuffer());g.bufferData(g.ARRAY_BUFFER,new Uint8Array(n),g.STATIC_DRAW);g.readPixels(1,1,1,1,g.RGBA,g.UNSIGNED_BYTE,new Uint8Array(4));return 'buffer '+n+(g.isContextLost()?' LOST':' ok')+' '+g.getError()};if(top===self&&/webgl|windy/.test(location.host))setTimeout(()=>{const M={antialias:false,preserveDrawingBuffer:false,powerPreference:'high-performance',alpha:true,depth:true,stencil:true,premultipliedAlpha:true};T('webgl','webgl',{},64,64);T('webgl2','webgl2',{},64,64);T('webgl2 no antialias','webgl2',{antialias:false},64,64);T('webgl2 fast','webgl2',{powerPreference:'high-performance'},64,64);T('webgl2 stencil','webgl2',{stencil:true,depth:true},64,64);T('webgl2 stencil no aa','webgl2',{stencil:true,depth:true,antialias:false},64,64);T('webgl stencil no aa','webgl',{stencil:true,depth:true,antialias:false},64,64);T('windy small','webgl2',M,64,64);T('windy big','webgl2',M,1242,2436);T('webgl2 big','webgl2',{},1242,2436);for(const n of [16,64,128,256,512,1024,2048])T('texture '+n,'webgl2',{},64,64,g=>up(g,n,n,g.RGBA,g.UNSIGNED_BYTE,new Uint8Array(n*n*4)));for(const n of [1000,60000,70000,300000,2000000])T('buffer '+n,'webgl2',{},64,64,g=>bf(g,n))},5000);"
"setTimeout(()=>p('after 12 s',[...document.querySelectorAll('canvas')].map(c=>c.className+' '+c.width+'x'+c.height+' shown '+c.clientWidth+'x'+c.clientHeight).join(' | ')||'no canvas'),12000)}})()";

static id (*was)(id, SEL, CGRect, WKWebViewConfiguration *);

static id
made(id self, SEL op, CGRect frame, WKWebViewConfiguration *configuration)
{
	WKUserContentController *controller = configuration.userContentController;
	static const char marked;

	if (controller != nil && objc_getAssociatedObject(controller, &marked) == nil) {
		objc_setAssociatedObject(controller, &marked, @YES, OBJC_ASSOCIATION_RETAIN);
		@try {
			[controller addScriptMessageHandler:[HakiosWebConsole new] name:@"hakiosweb"];
			[controller addUserScript:[[WKUserScript alloc] initWithSource:script
			    injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:NO]];
			say(@"listening to a web view");
		} @catch (NSException *e) {
			say([@"not listening: " stringByAppendingString:e.description]);
		}
	}
	return was(self, op, frame, configuration);
}

__attribute__((constructor))
static void
hakios_webconsole_init(void)
{
	Method m = class_getInstanceMethod(objc_getClass("WKWebView"), @selector(initWithFrame:configuration:));

	if (m == NULL) {
		say(@"no WKWebView here");
		return;
	}
	was = (id (*)(id, SEL, CGRect, WKWebViewConfiguration *))method_setImplementation(m, (IMP)made);
	say(@"ready");
}
