/*
 * Part of the loader (included by loader.c, not compiled alone): loader { uefi-wifi; }: the OnePlus Ace 5's Wi-Fi chip
 * (WCN7850 on PCIe 0) given its supplies and clocks through the firmware's own drivers, before the kernel starts.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * The order, the values and the checks are github.com/tycykp/UniXNU-OnePlus-Ace5's (commit aaa100d1, uefi-overlay's
 * GiuliaInitrdDxe/WifiPcie.c and its headers, taken as they are in giulia_wifi/): nine supplies asked of RPMh, WLAN_EN
 * high, PCIe 0's two power domains and twelve clocks through ClockDxe, CESTA's D0 request, the resets, the PHY's sequence.
 * This file is WifiPcie.c for a loader without EDK2. It ends with PERST# low and the link not started: the kernel
 * (drivers/board/pcie.c) lets the chip out of reset, trains the link and does everything after that.
 *
 * Only with boot-arg nw=N or pcie=N, and once for as long as the loader stays in memory: the supplies and clocks stay on
 * between runs, the kernel turns the chip itself off (WLAN_EN, PERST#) on its way back.
 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wsign-compare"
#include "giulia_wifi/WifiPciePolicy.h"
#include "giulia_wifi/WifiPciePhy.h"
#include "giulia_wifi/WifiPowerCache.h"
#include "giulia_wifi/WifiPcieCesta.h"
#pragma clang diagnostic pop

#define WP_UNSUPPORTED  (EFI_ERROR_BIT | 3)
#define WP_NOT_READY    (EFI_ERROR_BIT | 6)
#define WP_DEVICE_ERROR (EFI_ERROR_BIT | 7)
#define WP_ACCESS       (EFI_ERROR_BIT | 15)
#define WP_COMPROMISED  (EFI_ERROR_BIT | 33)

/* Qualcomm's RPMh and command database protocols, by slot; ClockDxe's as QcomPkg's Protocol/EFIClock.h has it */
struct wp_table { uint64_t version; void *methods[24]; };
struct wp_clock {
	uint64_t version;
	efi_status (EFIAPI *get_id)(struct wp_clock *, const char *, uint64_t *);
	efi_status (EFIAPI *enable)(struct wp_clock *, uint64_t);
	efi_status (EFIAPI *disable)(struct wp_clock *, uint64_t);
	efi_status (EFIAPI *is_enabled)(struct wp_clock *, uint64_t, uint8_t *);
	efi_status (EFIAPI *is_on)(struct wp_clock *, uint64_t, uint8_t *);
	efi_status (EFIAPI *set_hz)(struct wp_clock *, uint64_t, uint32_t, uint32_t, uint32_t *);
	efi_status (EFIAPI *get_hz)(struct wp_clock *, uint64_t, uint32_t *);
	void *calc_hz;
	efi_status (EFIAPI *select_external)(struct wp_clock *, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
	efi_status (EFIAPI *domain_id)(struct wp_clock *, const char *, uint64_t *);
	efi_status (EFIAPI *domain_enable)(struct wp_clock *, uint64_t);
	efi_status (EFIAPI *domain_disable)(struct wp_clock *, uint64_t);
};
typedef efi_status (EFIAPI *wp_query)(struct wp_table *, const char *, uint32_t *);
typedef efi_status (EFIAPI *wp_aux)(struct wp_table *, const char *, uint8_t *, void *, uint32_t *);
typedef efi_status (EFIAPI *wp_valid)(uint32_t, uint8_t *);
typedef efi_status (EFIAPI *wp_create)(uint32_t, const char *, void **);
typedef efi_status (EFIAPI *wp_issue)(void *, uint32_t, uint8_t, uint32_t, uint32_t, uint32_t *);
typedef efi_status (EFIAPI *wp_wait)(void *, uint32_t);
typedef efi_status (EFIAPI *wp_find_vote)(uint32_t, GW_COMMAND **);

/* the DXE services (PI specification, volume 2): the firmware's map of what is registers */
struct wp_space { uint64_t base, length, capabilities, attributes; uint32_t type; uint32_t pad; void *image, *device; };
struct wp_dxe {
	efi_table_header hdr;
	efi_status (EFIAPI *add)(uint32_t type, uint64_t base, uint64_t length, uint64_t capabilities);
	void *allocate, *free, *remove;
	efi_status (EFIAPI *describe)(uint64_t base, struct wp_space *);
	efi_status (EFIAPI *set_attributes)(uint64_t base, uint64_t length, uint64_t attributes);
};
enum { WP_SPACE_NONE = 0, WP_SPACE_MMIO = 3 };
#define WP_UNCACHED     1ULL

static struct wp_table *wp_rpmh, *wp_db;
static struct wp_clock *wp_clk;
static struct wp_dxe *wp_dxe;
static void *wp_client;
static struct gw_report wp_report;
static struct gce_state wp_cesta;
static uint32_t wp_address[GW_RAILS], wp_old_vote[GW_RAILS][3];         /* voltage, mode, enable */
static uint8_t wp_old_valid[GW_RAILS][3];
static uint64_t wp_clock_id[GW_CLOCKS_COUNT], wp_domain_id[GW_DOMAINS_COUNT];
static uint32_t wp_old_hz[2], wp_old_pipe;
static int wp_pipe_changed;

/* the chip's seven supplies, then the two of the SoC's PCIe PHY; in mV, and the most the phone's tree allows each */
static const char *const wp_rail[GW_RAILS] = {
	"ldob15", "ldoc3", "smpi4", "smpc2", "smpc3", "smpc6", "smpc1", "ldoi1", "ldoi3" };
/* smpi4: the chip's own table (nw.c's "ol cpr" lines, 2026-12-28) asks VDD095_PMU 940, and cnss2 adds 14 for the way there: 956, not
 * the tree's 940. The others' tree values cover what it asks: S2C 974, S3C 914, S1C 1314, S6C 1864. */
static const uint32_t wp_mv[GW_RAILS] = { 1800, 1200, 956, 976, 916, 1864, 1316, 880, 1200 };
static const uint32_t wp_max_mv[GW_RAILS] = { 1800, 1200, 1004, 1036, 1064, 2000, 1348, 912, 1200 };
static const char *const wp_clock_name[GW_CLOCKS_COUNT] = {
	"gcc_aggre_noc_pcie_axi_clk", "gcc_cnoc_pcie_sf_axi_clk", "gcc_ddrss_pcie_sf_qtb_clk", "gcc_pcie_0_cfg_ahb_clk",
	"gcc_pcie_0_mstr_axi_clk", "gcc_pcie_0_slv_axi_clk", "gcc_pcie_0_slv_q2a_axi_clk", "gcc_pcie_0_aux_clk",
	"gcc_pcie_0_phy_rchng_clk", "gcc_cfg_noc_pcie_anoc_ahb_clk", "tcsr_pcie_0_clkref_en", "gcc_pcie_0_pipe_clk" };
static const uint64_t wp_base[] = {
	0, 0x100000, 0x1c00000, 0x1c06000, 0x60000000, 0x60001000, 0x60100000, 0x1ff1100, 0x162000 };
static const uint64_t wp_gpio[] = { 0xf110000, 0xf15e000, 0xf15f000, 0xf160000, 0xf111000, 0xf112000, 0xf113000 };

static uint32_t
wp_rd(uint64_t at)
{
	uint32_t v;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (v) : "r" (at) : "memory");
	__asm__ volatile ("dsb sy" ::: "memory");
	return v;
}

static void
wp_wr(uint64_t at, uint32_t v)
{
	__asm__ volatile ("dsb sy" ::: "memory");
	__asm__ volatile ("str %w0, [%1]" : : "rZ" (v), "r" (at) : "memory");
}

static uint64_t
wp_at(unsigned region, unsigned offset)
{
	return region == GW_GPIO ? wp_gpio[offset / 0x1000] + offset % 0x1000 : wp_base[region] + offset;
}

static unsigned wp_read(void *c, unsigned region, unsigned offset) { return wp_rd(wp_at(region, offset)); }
static void wp_write(void *c, unsigned region, unsigned offset, unsigned v) { wp_wr(wp_at(region, offset), v); }
static void wp_delay(void *c, unsigned us) { BS->stall(us); }

static const uint64_t wp_cesta_base[3] = { 0x1d01000, 0x1d07000, 0x1d05000 };
static unsigned wp_cesta_read(void *c, unsigned region, unsigned offset) { return wp_rd(wp_cesta_base[region] + offset); }
static void
wp_cesta_write(void *c, unsigned region, unsigned offset, unsigned v)
{
	if (region < 2) {
		wp_wr(wp_cesta_base[region] + offset, v);
	}
}

/* nothing on the link: PERST# low, and the link's state machine stopped (or its controller held in reset) */
static int
wp_cesta_quiescent(void *c)
{
	uint32_t perst = wp_rd(0xf15e004), reset, ltssm;

	if (perst == ~0u || (perst & 2)) {
		wp_cesta.region = GCE_GPIO_STATUS; wp_cesta.offset = 94; wp_cesta.value = perst;
		return 0;
	}
	reset = wp_rd(0x16b000);
	if (reset == ~0u) {
		wp_cesta.region = GCE_GCC_STATUS; wp_cesta.offset = 0xb000; wp_cesta.value = reset;
		return 0;
	}
	if (reset & 1) {
		return 1;
	}
	ltssm = wp_rd(0x1c001b0);
	if (ltssm == ~0u || (ltssm & 0x100)) {
		wp_cesta.region = GCE_PARF_STATUS; wp_cesta.offset = 0x1b0; wp_cesta.value = ltssm;
		return 0;
	}
	return 1;
}
static const struct gce_io wp_cesta_io = { NULL, wp_cesta_read, wp_cesta_write, wp_delay, wp_cesta_quiescent };

/* each step before it is made: a phone that does not survive one has its name as the log's last line */
static void
wp_step(void *c, struct gw_report *r)
{
	static const char *const names[] = { "?", "start", "firmware interfaces", "names", "register map", "pins", "supply", "WLAN_EN",
		"power domain", "clock", "resets", "PHY", "PHY's clock", "link", "configuration", "identity", "done", "CESTA", "ready" };

	print("wifi: %s %x%s\n", names[r->stage < 19 ? r->stage : 0], (uint64_t)r->detail, r->error ? " FAILED" : "");
	if (r->error) {
		print("wifi: error %d firmware %x supplies %x clocks %x PHY %x root %x\n", (uint64_t)r->error, r->firmware_status,
		    (uint64_t)r->rails, (uint64_t)r->clocks, (uint64_t)r->phy, (uint64_t)r->root_device);
	}
	flush_log();
}

static efi_status
wp_vote(uint32_t address, uint32_t value)
{
	uint32_t request = 0;
	efi_status s = ((wp_issue)wp_rpmh->methods[18])(wp_client, 0, 1, address, value, &request);

	if (!EFI_ERROR(s) && request != 0) {
		s = ((wp_wait)wp_rpmh->methods[11])(wp_client, request);
	}
	return s;
}

/* a supply back to what the firmware had asked; what it had never said is left as it is, not taken for zero */
static void
wp_rail_back(unsigned i)
{
	static const uint32_t offset[3] = { 0, 8, 4 };

	for (int j = 2; j >= 0; j--) {
		if (!wp_old_valid[i][j]) {
			wp_report.retained_rails |= 1u << i;
			continue;
		}
		efi_status s = wp_vote(wp_address[i] + offset[j], wp_old_vote[i][j]);
		if (EFI_ERROR(s)) {
			wp_report.cleanup_status = s;
		}
	}
}

static int
wp_clock_off(unsigned i)
{
	uint32_t actual = 0;
	efi_status s = wp_clk->disable(wp_clk, wp_clock_id[i]);

	if (i == GW_PIPE_CLOCK && wp_pipe_changed) {
		(void)wp_clk->select_external(wp_clk, wp_clock_id[i], 0, wp_old_pipe, 2, 0, 0, 0);
		wp_pipe_changed = 0;
	}
	if ((i == 7 || i == 8) && wp_old_hz[i - 7] != 0) {
		(void)wp_clk->set_hz(wp_clk, wp_clock_id[i], wp_old_hz[i - 7], 3, &actual);
	}
	if (EFI_ERROR(s)) {
		wp_report.cleanup_status = s;
	}
	return EFI_ERROR(s);
}

static efi_status
wp_clock_on(unsigned i)
{
	efi_status s = 0;
	uint32_t actual = 0;
	uint8_t on = 0;

	if (i == GW_PIPE_CLOCK) {               /* from the PHY (0), not the crystal (2) */
		uint32_t before = wp_rd(0x16b070), after;

		if (before == ~0u || ((before & 3) != 0 && (before & 3) != 2)) {
			return WP_COMPROMISED;
		}
		wp_old_pipe = before & 3;
		s = wp_clk->select_external(wp_clk, wp_clock_id[i], 125000000, 0, 2, 0, 0, 0);
		wp_pipe_changed = 1;
		after = wp_rd(0x16b070);
		wp_report.pipe_source = wp_old_pipe << 16 | (after & 0xffff);
		if (!EFI_ERROR(s) && (after == ~0u || (after & 3) != 0)) {
			s = WP_DEVICE_ERROR;
		}
	}
	if (i == 7 || i == 8) {                 /* the aux and rate change clocks from the crystal */
		(void)wp_clk->get_hz(wp_clk, wp_clock_id[i], &wp_old_hz[i - 7]);
		s = wp_clk->set_hz(wp_clk, wp_clock_id[i], 19200000, 3, &actual);
		if (!EFI_ERROR(s) && actual != 19200000) {
			s = WP_UNSUPPORTED;
		}
	}
	if (!EFI_ERROR(s)) {
		s = wp_clk->enable(wp_clk, wp_clock_id[i]);
	}
	if (!EFI_ERROR(s)) {
		/* (the AXI and pipe clocks run only once the link asks: asked for is all they can be now) */
		s = i == 3 || i == 7 ? wp_clk->is_on(wp_clk, wp_clock_id[i], &on) : wp_clk->is_enabled(wp_clk, wp_clock_id[i], &on);
		if (!EFI_ERROR(s) && !on) {
			s = WP_NOT_READY;
		}
	}
	if (EFI_ERROR(s)) {
		(void)wp_clock_off(i);
	}
	return s;
}

static int
wp_resource(void *c, unsigned kind, unsigned i, int enable)
{
	efi_status s = 0;

	if (kind == GW_CESTA) {
		int error = enable ? gce_take(&wp_cesta_io, &wp_cesta) : gce_restore(&wp_cesta_io, &wp_cesta);

		print("wifi: CESTA %s: %d, version %x, shape %x %x, was %x, now channel %d, last register %d:%x = %x\n",
		    enable ? "taken" : "given back", (uint64_t)error, (uint64_t)wp_cesta.version, (uint64_t)wp_cesta.geometry,
		    (uint64_t)wp_cesta.geometry2, (uint64_t)wp_cesta.update, (uint64_t)wp_cesta.target, (uint64_t)wp_cesta.region,
		    (uint64_t)wp_cesta.offset, (uint64_t)wp_cesta.value);
		s = error ? WP_DEVICE_ERROR : 0;
	} else if (kind == GW_RAIL) {
		uint32_t mv = wp_mv[i] > wp_old_vote[i][0] ? wp_mv[i] : wp_old_vote[i][0];

		if (!enable) {
			wp_rail_back(i);
			return 0;
		}
		s = wp_vote(wp_address[i], mv);
		if (!EFI_ERROR(s)) {
			s = wp_vote(wp_address[i] + 8, 7);      /* full power mode */
		}
		if (!EFI_ERROR(s)) {
			s = wp_vote(wp_address[i] + 4, 1);
		}
		if (EFI_ERROR(s)) {
			wp_rail_back(i);
		}
	} else if (kind == GW_DOMAIN) {
		s = enable ? wp_clk->domain_enable(wp_clk, wp_domain_id[i]) : wp_clk->domain_disable(wp_clk, wp_domain_id[i]);
	} else if (kind == GW_CLOCK) {
		if (!enable) {
			return wp_clock_off(i);
		}
		s = wp_clock_on(i);
	} else {
		s = WP_UNSUPPORTED;
	}
	if (EFI_ERROR(s)) {
		if (enable) {
			wp_report.firmware_status = s;
		} else {
			wp_report.cleanup_status = s;
		}
	}
	return EFI_ERROR(s);
}

static efi_status
wp_map(uint64_t base, uint64_t length)
{
	struct wp_space d;
	efi_status s = wp_dxe->describe(base, &d);

	if (EFI_ERROR(s)) {
		return s;
	}
	if (base < d.base || length > d.length || base - d.base > d.length - length) {
		return WP_UNSUPPORTED;
	}
	if (d.type == WP_SPACE_NONE) {
		s = wp_dxe->add(WP_SPACE_MMIO, base, length, WP_UNCACHED);
		if (EFI_ERROR(s)) {
			return s;
		}
	} else if (d.type != WP_SPACE_MMIO) {
		return WP_ACCESS;
	}
	return wp_dxe->set_attributes(base, length, WP_UNCACHED);
}

/* everything found by its name and checked, before anything is changed */
static efi_status
wp_prepare(void)
{
	static const efi_guid rpmh_guid = { 0xe1d0b573, 0xf29f, 0x495d, { 0x93, 0x52, 0xca, 0x0d, 0xd4, 0x2a, 0x0a, 0x74 } };
	static const efi_guid db_guid = { 0x1c34f691, 0xd33d, 0x4e14, { 0xb8, 0xf8, 0x32, 0xc6, 0xc0, 0x29, 0xe9, 0x5b } };
	static const efi_guid clock_guid = { 0x241afae6, 0x885f, 0x4f6c, { 0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5 } };
	static const efi_guid dxe_guid = { 0x05ad34ba, 0x6f02, 0x4214, { 0x95, 0x2e, 0x4d, 0xa0, 0x39, 0x8e, 0x2b, 0xb9 } };
	static const uint8_t rpmh_slots[] = { 1, 5, 9, 11, 18 }, db_slots[] = { 1, 5, 6, 7 };
	static const char *const domains[GW_DOMAINS_COUNT] = { "gcc_pcie_0_gdsc", "gcc_pcie_0_phy_gdsc" };
	static const uint64_t maps[][2] = {
		{ 0x16b000, 0x1000 }, { 0x16c000, 0x1000 }, { 0x1c00000, 0x3000 }, { 0x1c06000, 0x2000 }, { 0x60000000, 0x2000 },
		{ 0x60100000, 0x1000 }, { 0x1ff1000, 0x1000 }, { 0x162000, 0x1000 }, { 0x1d01000, 0x3000 }, { 0x1d05000, 0x2000 },
		{ 0x1d07000, 0x7000 } };
	struct gw_report *r = &wp_report;
	uint32_t slave;
	uint8_t valid = 0;
	efi_status s;

	r->stage = GW_ABI;
	for (uint64_t i = 0; ST->tables != NULL && i < ST->nr_tables && i < 32; i++) {
		if (memcmp(&ST->tables[i].guid, &dxe_guid, sizeof(dxe_guid)) == 0) {
			wp_dxe = ST->tables[i].table;
		}
	}
	if (wp_dxe == NULL || EFI_ERROR(s = BS->locate_protocol(&rpmh_guid, NULL, (void **)&wp_rpmh)) ||
	    EFI_ERROR(s = BS->locate_protocol(&db_guid, NULL, (void **)&wp_db)) ||
	    EFI_ERROR(s = BS->locate_protocol(&clock_guid, NULL, (void **)&wp_clk))) {
		return wp_dxe == NULL ? WP_UNSUPPORTED : s;
	}
	print("wifi: firmware interfaces: RPMh %x, command database %x, clocks %x\n", wp_rpmh->version, wp_db->version, wp_clk->version);
	/* the versions these slots were read out of (the giulia package's drivers): another one may have others there */
	if (wp_rpmh->version != 0x10001 || wp_db->version != 0x10000 || wp_clk->version != 0x1000a) {
		return WP_UNSUPPORTED;
	}
	for (unsigned i = 0; i < sizeof(rpmh_slots); i++) {
		if (wp_rpmh->methods[rpmh_slots[i]] == NULL) {
			return WP_UNSUPPORTED;
		}
	}
	for (unsigned i = 0; i < sizeof(db_slots); i++) {
		if (wp_db->methods[db_slots[i]] == NULL) {
			return WP_UNSUPPORTED;
		}
	}
	r->stage = GW_RESOLVE;
	for (unsigned i = 0; i < GW_RAILS; i++) {
		r->detail = i;
		if (EFI_ERROR(s = ((wp_query)wp_db->methods[1])(wp_db, wp_rail[i], &wp_address[i])) ||
		    EFI_ERROR(s = ((wp_query)wp_db->methods[7])(wp_db, wp_rail[i], &slave))) {
			return s;
		}
		if (slave != 4 || (wp_address[i] >> 16) != 4 || (wp_address[i] & 15)) {
			return WP_UNSUPPORTED;
		}
		for (unsigned j = 0; j < i; j++) {
			if (wp_address[i] == wp_address[j]) {
				return WP_COMPROMISED;
			}
		}
	}
	for (unsigned i = 0; i < GCB_NODES; i++) {
		const char *name = gcb_name(i);
		uint32_t address = 0, size = 0, result = ~0u;
		uint8_t length = 8, aux[8] = { 0 };

		if (name == NULL) {
			continue;
		}
		r->detail = 0x400 + i;
		if (EFI_ERROR(s = ((wp_query)wp_db->methods[1])(wp_db, name, &address)) ||
		    EFI_ERROR(s = ((wp_query)wp_db->methods[7])(wp_db, name, &slave)) ||
		    EFI_ERROR(s = ((wp_query)wp_db->methods[5])(wp_db, name, &size))) {
			return s;
		}
		if (slave != 5 || (address >> 16) != 5 || (address & 3) || size != sizeof(aux)) {
			return WP_UNSUPPORTED;
		}
		if (EFI_ERROR(s = ((wp_aux)wp_db->methods[6])(wp_db, name, &length, aux, &result))) {
			return s;
		}
		if (result != 0 || !gcb_vote(i, aux, length, &wp_cesta.bw_floor[i])) {
			return WP_COMPROMISED;
		}
		wp_cesta.bw_ready |= 1u << i;
	}
	if (wp_cesta.bw_ready != GCB_PATH_MASK) {
		return WP_NOT_READY;
	}
	for (unsigned i = 0; i < GW_CLOCKS_COUNT; i++) {
		r->detail = 0x100 + i;
		if (EFI_ERROR(s = wp_clk->get_id(wp_clk, wp_clock_name[i], &wp_clock_id[i]))) {
			return s;
		}
	}
	for (unsigned i = 0; i < GW_DOMAINS_COUNT; i++) {
		r->detail = 0x200 + i;
		if (EFI_ERROR(s = wp_clk->domain_id(wp_clk, domains[i], &wp_domain_id[i]))) {
			return s;
		}
	}
	if (EFI_ERROR(((wp_valid)wp_rpmh->methods[1])(2, &valid)) || !valid) {
		return WP_UNSUPPORTED;
	}
	r->stage = GW_MAP;
	for (unsigned i = 0; i < sizeof(maps) / sizeof(maps[0]); i++) {
		r->detail = i;
		if (EFI_ERROR(s = wp_map(maps[i][0], maps[i][1]))) {
			return s;
		}
	}
	s = ((wp_create)wp_rpmh->methods[5])(2, "ios-hyper-wifi", &wp_client);
	if (EFI_ERROR(s) || wp_client == NULL) {
		return EFI_ERROR(s) ? s : WP_NOT_READY;
	}
	/* what the firmware has asked of each supply so far: never lowered below it, and put back if this fails */
	r->stage = GW_RESOLVE;
	for (unsigned i = 0; i < GW_RAILS; i++) {
		static const uint32_t offset[3] = { 0, 8, 4 };

		for (unsigned j = 0; j < 3; j++) {
			GW_COMMAND *command = NULL;
			int have = 0, cache;

			r->detail = 0x300 + i * 3 + j;
			s = ((wp_find_vote)wp_rpmh->methods[9])(wp_address[i] + offset[j], &command);
			if (EFI_ERROR(s)) {
				return s;
			}
			cache = gw_cached_vote(command, wp_address[i] + offset[j], &wp_old_vote[i][j], &have);
			if (cache != GW_CACHE_OK) {
				return cache == GW_CACHE_BUSY ? WP_NOT_READY : WP_COMPROMISED;
			}
			wp_old_valid[i][j] = (uint8_t)have;
		}
		print("wifi: %s at %x: asked %d mV, mode %d, on %d (known %d%d%d); to be %d mV\n", wp_rail[i], (uint64_t)wp_address[i],
		    (uint64_t)wp_old_vote[i][0], (uint64_t)wp_old_vote[i][1], (uint64_t)wp_old_vote[i][2], (uint64_t)wp_old_valid[i][0],
		    (uint64_t)wp_old_valid[i][1], (uint64_t)wp_old_valid[i][2], (uint64_t)wp_mv[i]);
		if (wp_old_vote[i][0] > wp_max_mv[i] || wp_old_vote[i][1] > 7 || wp_old_vote[i][2] > 1) {
			return WP_COMPROMISED;
		}
	}
	return 0;
}

/*
 * The supplies Clover has on while its Wi-Fi hears 5 GHz (read there, 2026-12-28: /sys/class/regulator) beside the chip's own: what the
 * firmware has asked of each so far; and BOB1, the PMIC's boost converter, asked for as Android has it, 3296 mV and on (its mode is left).
 */
static void
wp_board_supplies(int look)
{
	static const char *const names[] = { "bobb1", "bobb2", "ldob1", "ldob5", "ldob14" };
	static const uint32_t offset[3] = { 0, 8, 4 };

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		uint32_t address = 0, slave = 0, vote[3] = { 0 };
		int have[3] = { 0 };
		efi_status s = ((wp_query)wp_db->methods[1])(wp_db, names[i], &address);

		if (EFI_ERROR(s) || EFI_ERROR(((wp_query)wp_db->methods[7])(wp_db, names[i], &slave)) || slave != 4 || (address >> 16) != 4) {
			print("wifi: %s: not in the command database\n", names[i]);
			continue;
		}
		for (unsigned j = 0; j < 3; j++) {
			GW_COMMAND *command = NULL;

			if (!EFI_ERROR(((wp_find_vote)wp_rpmh->methods[9])(address + offset[j], &command))) {
				(void)gw_cached_vote(command, address + offset[j], &vote[j], &have[j]);
			}
		}
		print("wifi: %s at %x: asked %d mV, mode %d, on %d (known %d%d%d)\n", names[i], (uint64_t)address, (uint64_t)vote[0],
		    (uint64_t)vote[1], (uint64_t)vote[2], (uint64_t)have[0], (uint64_t)have[1], (uint64_t)have[2]);
		if (i == 0 && !look && (vote[0] < 3296 || vote[2] != 1) && vote[0] <= 3960) {
			efi_status a = wp_vote(address, 3296), b = wp_vote(address + 4, 1);

			print("wifi: %s: asked 3296 mV, on: %x %x\n", names[i], a, b);
		}
	}
}

/* look: 1 only what can be found by reading (nw_loader=1), 0 all of it */
static void
wifi_power_start(int look)
{
	static const struct gw_bus bus = { NULL, wp_read, wp_write, wp_delay, wp_resource, wp_step };
	static int done;
	efi_status s;

	if (!PLAT->uefi_wifi) {
		return;
	}
	if (done) {
		print("wifi: supplies and clocks already %s by an earlier run\n", done == 2 ? "on" : "tried, and FAILED,");
		return;
	}
	memset(&wp_report, 0, sizeof(wp_report));
	memset(&wp_cesta, 0, sizeof(wp_cesta));
	wp_report.version = 5;
	s = wp_prepare();
	if (EFI_ERROR(s)) {
		print("wifi: not prepared: stage %d detail %x status %x (nothing was changed)\n", (uint64_t)wp_report.stage,
		    (uint64_t)wp_report.detail, s);
		done = 1;
		return;
	}
	wp_board_supplies(look);
	if (look) {
		print("wifi: looked only: every name, version and register window is there\n");
		return;
	}
	done = 1;
	(void)gw_bringup_mode(&bus, &wp_report, gw_phy_sequence, sizeof(gw_phy_sequence) / sizeof(gw_phy_sequence[0]), 1);
	if (wp_report.error == 0) {
		done = 2;
	}
	print("wifi: %s: supplies %x, clocks %x, PHY %x, root port %x, link capability %x, WLAN_EN %x, reference clock %x\n",
	    wp_report.error ? "FAILED" : "supplies and clocks on, the chip held in reset for the kernel", (uint64_t)wp_report.rails,
	    (uint64_t)wp_report.clocks, (uint64_t)wp_report.phy, (uint64_t)wp_report.root_device, (uint64_t)wp_report.link_cap,
	    (uint64_t)wp_report.gpio_after, (uint64_t)wp_report.ref_clock);
	flush_log();
}
