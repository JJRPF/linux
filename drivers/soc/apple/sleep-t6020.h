// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * T6020 (M2 Pro) sleep profile, included by sleep.c after sleep-t8103.h.
 *
 * The CPU side is T8103's (the same ACC and CYC controls, the same last WFI, the same PAC
 * restore), so those pieces are used as they are. The commit and wake are the ones Aura's
 * SYSTEM_SUSPEND runs on a J414s (images 102 to 130, psci_ctl 0xc16dcb3f / 241), which has
 * put it into S2R and brought it back since 2026-11-25, step for step: SEP, the coprocessors
 * halted, AFR and SIO, the ATC domains, the PCIe root complex's teardown, the always-on and
 * PMP domains, every other domain macOS has off (lowered only, never raised), the fabric's
 * auto-PM floor, the clusters, the clocks, the AMCC error enables, macOS's memory-controller
 * writes, the wake mask, the S2R timer twice. It writes no SPMI notify and no cluster APSC
 * bit, which that entry does not either. The wake undoes it in Aura's order.
 *
 * That entry ran from Aura, after Linux's own; under this driver it is untested, so a deep
 * sleep is a dry run unless apple_sleep.untested_commit=1.
 */

#include "sleep-t6020-tables.h"

extern u8 apple_rtkit_polled_fail_stage;
extern u8 apple_rtkit_polled_fail_seen;
extern u8 apple_rtkit_polled_fail_ep;
extern u8 apple_rtkit_polled_fail_status;

#define T6020_WAKE_MASK		0x0c
#define T6020_WAKE_STATUS	0x30
#define T6020_WAKE_WORDS	9

/* "ps" (PMGR main, 0x28e080000) */
#define T6020_PS_FABRIC		0x210
#define T6020_FABRIC_VAL	0x1000030f
#define T6020_CLUSTER_E		0x8000
#define T6020_CLUSTER_P0	0x8004
#define T6020_CLUSTER_P1	0x8008
#define T6020_CLUSTER_BUSY	BIT(4)
/* The other complexes, in Aura's order: P0, P1, ANE, display, AVE (soc-clusters 1, 2, 3, 6, 4) */
static const u32 t6020_clusters[] = { 0x8004, 0x8008, 0x800c, 0x8018, 0x8010 };
/* ATCn_PCIE, then ATCn_COMMON (macOS has them off; Linux's DT keeps them on) */
static const u32 t6020_atc[] = { 0x278, 0x288, 0x298, 0x2a8, 0x228, 0x230, 0x238, 0x240 };
/* PMP, then PMS_SRAM */
static const u32 t6020_pmp[] = { 0x2c8, 0x2d0 };
/* "ps-east" (0x290280000) */
#define T6020_EAST_SEP		0xc00
#define T6020_EAST_FABRIC0	0x178
#define T6020_EAST_FABRIC1	0x418
#define T6020_EAST_SIO		0x1c0
#define T6020_EAST_SIO_CPU	0x1e0
#define T6020_EAST_ANS2		0x1a8
#define T6020_EAST_APCIE_GP	0x198
#define T6020_SEP_GATE_US	500000
/* "ps-mini" (0x29e280000): ATC1..3_USB_AON, then MSG */
static const u32 t6020_aon[] = { 0x98, 0xa0, 0xa8, 0x78 };
/* "ps-aon" (0x29e5c0000) */
#define T6020_S2R_TIMER		0x4000
/* AFR, in GFX's PMGR block; off only when the mini word says nothing holds it */
#define T6020_AFR		0x404e80100ULL
#define T6020_GFX_PS		0x404e80108ULL
#define T6020_MINI_AFR_HOLD	0x29e2cd010ULL
#define T6020_MINI_AFR_BITS	0xc0000
/* The PCIe root complex's teardown macOS writes before APCIE goes down */
#define T6020_PCIE_RC		0x59e008000ULL
#define T6020_PCIE_PHY		0x59c000400ULL
/* The PLL-off word and the clock generator's mux words, outside "ps"'s window */
#define T6020_PLL		0x28e224000ULL
#define T6020_CLKGEN		0x28e038000ULL
#define T6020_AXI2AF		0x39a000000ULL
/* AMCC: four instances of four planes; the error enables at +0x21000 */
#define T6020_AMCC(i, p, w)	(0x200000000ULL + (i) * 0x1000000ULL + (p) * 0x40000 + 0x21000 + 8 * (w))
#define T6020_AMCC_N		4
#define T6020_AMCC_PLANES	4
#define T6020_AMCC_DSID_AGE_OUT	BIT(26)
#define T6020_AMCC_UNEXP_RT_HIT	BIT(8)
#define T6020_WDT_COMMIT_SECS	90	/* GH-5 C29: 90, not 60, so the reset time tells our WD1 from the engine's WD2 */
#define T6020_WDT_RESUME_SECS	35
#define T6020_TIMEOUT_US	10000
#define T6020_LOWER_US		2000

/*
 * The coprocessors macOS halts before the commit (after their RTKit idle): mailbox control
 * (+0x8114) and CPU_CONTROL (+0x44) to 0. Only where the coprocessor's domain is still on: a
 * gated block's registers never answer.
 */
static const struct {
	u64 base;
	u32 ctrl;
	u64 ps;
} t6020_asc[] = {
	{ 0x406400000ULL, 0x21100, T6020_GFX_PS },		/* gfx-asc */
	{ 0x347400000ULL, 0x24400, 0x290280000ULL + T6020_EAST_ANS2 },	/* ans */
	{ 0x39bc00000ULL, 0x29900, 0x290280000ULL + T6020_EAST_SIO_CPU },	/* sio */
	{ 0x28ec00000ULL, 0x21100, 0x28e080000ULL + 0x2c8 },	/* pmp */
};
#define T6020_PS_CLEAR (BIT(31) | BIT(28) | BIT(12) | BIT(11) | BIT(10) | BIT(9) | BIT(8) | 0xf)
/* What a PS word is written back with: not the reset, disable and flag bits */
#define T6020_PS_BACK_MASK (BIT(11) | BIT(9) | BIT(8))

static const u32 t6020_clkgen[] = { 0x160, 0x168, 0x164, 0x158, 0x16c };

/* Every page the commit reaches by its physical address, mapped at probe */
#define T6020_PAGE		SZ_16K
#define T6020_PAGES_MAX		160
#define T6020_LOWERED_MAX	ARRAY_SIZE(t6020_macos_off)

/* The 22 sources macOS leaves enabled (the ADT's ap-wake-sources), and the valid ones */
static const u32 t6020_wake_valid[T6020_WAKE_WORDS] = {
	0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
	0xffffffff, 0xffffffff, 0xffffffff, 0x0000007f,
};
static const u32 t6020_wake_sources[T6020_WAKE_WORDS] = {
	0x0c005000, 0x005e0900, 0x04200000, 0xc0000000, 0x0000003f, 0, 0x80000000, 0, 0,
};

static bool t6020_wake_mask_write = true;
module_param_named(t6020_wake_mask, t6020_wake_mask_write, bool, 0644);
/* DEBUG (GH-5 C37): Aura 130's working entry (psci_ctl[5] = 241) has no memory replay (bit 2) */
static bool t6020_replay = true;
module_param_named(t6020_replay, t6020_replay, bool, 0644);
/* DEBUG (GH-5 C37): Aura 130 halts the coprocessors last, after the AMCC step (psci_quiesce_asc) */
static bool t6020_asc_late;
module_param_named(t6020_asc_late, t6020_asc_late, bool, 0644);
static bool t6020_raise_on;
module_param_named(t6020_raise_on, t6020_raise_on, bool, 0644);
static bool t6020_sio_cpu_off;
module_param_named(t6020_sio_cpu_off, t6020_sio_cpu_off, bool, 0644);
MODULE_PARM_DESC(t6020_wake_mask, "T6020: write the wake mask and clear the latched status at the commit (0 = leave iBoot's, as Aura)");

static struct t6020_sleep {
	void __iomem *east, *mini, *clkgen, *pll, *axi2af;
	bool saved, attempt, committed, aic_masked;
	u32 wake_mask[T6020_WAKE_WORDS];
	u32 wake_entry[T6020_WAKE_WORDS];
	u32 sep, sio, sio_cpu, afr, fabric[3], cluster_e, cluster[ARRAY_SIZE(t6020_clusters)];
	u32 clkgen_val[ARRAY_SIZE(t6020_clkgen)], pll_val;
	u32 atc[ARRAY_SIZE(t6020_atc)], aon[ARRAY_SIZE(t6020_aon)], pmp[ARRAY_SIZE(t6020_pmp)];
	u32 amcc[T6020_AMCC_N][T6020_AMCC_PLANES][2];
	struct {
		u64 pa;
		u32 val;
	} lowered[T6020_LOWERED_MAX];
	unsigned int nlowered;
	struct {
		phys_addr_t pa;
		void __iomem *va;
	} page[T6020_PAGES_MAX];
	unsigned int npages;
	/* For the report: macOS-off words on before the pass and after it, coprocessors halted */
	unsigned int off_on_before, off_on_after, asc_halted, afr_lowered, pcie_rc;
	u8 asc_ctrl_pre[ARRAY_SIZE(t6020_asc)];
	u32 timeouts;
	int sep_gated;
} t6020_sleep;

static u32 t6020_wanted(unsigned int w)
{
	return t6020_wake_sources[w] & t6020_wake_valid[w];
}

static void __iomem *t6020_ioremap(struct apple_sleep *s, phys_addr_t pa, size_t len)
{
	void __iomem *base = ioremap_np(pa, len);

	if (base && devm_add_action_or_reset(s->dev, apple_sleep_iounmap, (void __force *)base))
		return NULL;
	return base;
}

static int t6020_page_add(struct apple_sleep *s, u64 pa)
{
	struct t6020_sleep *t = &t6020_sleep;
	phys_addr_t page = pa & ~(phys_addr_t)(T6020_PAGE - 1);
	unsigned int i;

	for (i = 0; i < t->npages; i++)
		if (t->page[i].pa == page)
			return 0;
	if (t->npages == T6020_PAGES_MAX)
		return -ENOSPC;
	t->page[t->npages].va = t6020_ioremap(s, page, T6020_PAGE);
	if (!t->page[t->npages].va)
		return -ENOMEM;
	t->page[t->npages++].pa = page;
	return 0;
}

/* A register by its physical address; every one used is mapped at probe */
static void __iomem *t6020_reg(u64 pa)
{
	struct t6020_sleep *t = &t6020_sleep;
	phys_addr_t page = pa & ~(phys_addr_t)(T6020_PAGE - 1);
	unsigned int i;

	for (i = 0; i < t->npages; i++)
		if (t->page[i].pa == page)
			return t->page[i].va + (pa - page);
	return NULL;
}

static int t6020_map_pages(struct apple_sleep *s)
{
	unsigned int i, p, w;
	int ret = 0;

	for (i = 0; !ret && i < ARRAY_SIZE(t6020_macos_off); i++)
		ret = t6020_page_add(s, t6020_macos_off[i]);
	for (i = 0; !ret && i < ARRAY_SIZE(t6020_macos_ps); i++)
		ret = t6020_page_add(s, t6020_macos_ps[i].pa);
	for (i = 0; !ret && i < ARRAY_SIZE(t6020_macos_mem); i++)
		ret = t6020_page_add(s, t6020_macos_mem[i].pa);
	for (i = 0; !ret && i < ARRAY_SIZE(t6020_asc); i++) {
		ret = t6020_page_add(s, t6020_asc[i].base + 0x44) ?:
		      t6020_page_add(s, t6020_asc[i].base + 0x8114) ?:
		      t6020_page_add(s, t6020_asc[i].ps);
	}
	for (i = 0; !ret && i < T6020_AMCC_N; i++)
		for (p = 0; !ret && p < T6020_AMCC_PLANES; p++)
			for (w = 0; !ret && w < 2; w++)
				ret = t6020_page_add(s, T6020_AMCC(i, p, w));
	if (!ret)
		ret = t6020_page_add(s, T6020_AFR) ?: t6020_page_add(s, T6020_MINI_AFR_HOLD) ?:
		      t6020_page_add(s, T6020_PCIE_RC) ?: t6020_page_add(s, T6020_PCIE_PHY);
	return ret;
}

static int t6020_sleep_map_regs(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	struct resource res;
	int ret;

	s->ps = t8103_map(s, "ps", T6020_CLUSTER_E + 0x1c, &res);
	t->east = t8103_map(s, "ps-east", T6020_EAST_FABRIC1 + 4, &res);
	t->mini = t8103_map(s, "ps-mini", 0xdc, &res);
	s->ps_aon = t8103_map(s, "ps-aon", T6020_S2R_TIMER + 4, &res);
	s->wake = t8103_map(s, "wake", T6020_WAKE_STATUS + 4 * T6020_WAKE_WORDS, &res);
	s->cpu_start = t8103_map(s, "cpu-start", CPU_START_CLUSTER(2) + 4, &res);
	s->wdt = t8103_map(s, "wdt", WDT_WD1_CTL + 4, &res);
	s->spmi = t8103_map(s, "spmi", 0x44, &res);
	if (IS_ERR(s->ps) || IS_ERR(t->east) || IS_ERR(t->mini) || IS_ERR(s->ps_aon) ||
	    IS_ERR(s->wake) || IS_ERR(s->cpu_start) || IS_ERR(s->wdt) || IS_ERR(s->spmi))
		return dev_err_probe(s->dev, -EINVAL,
				     "ps, ps-east, ps-mini, ps-aon, wake, cpu-start, wdt and spmi must all be mapped\n");
	/* Shared with their own drivers where they have one, so not claimed */
	t->clkgen = t6020_ioremap(s, T6020_CLKGEN, 0x1000);
	t->pll = t6020_ioremap(s, T6020_PLL, 0x100);
	t->axi2af = t6020_ioremap(s, T6020_AXI2AF, 0x1000);
	if (!t->clkgen || !t->pll || !t->axi2af)
		return dev_err_probe(s->dev, -ENOMEM, "clock, PLL or AXI2AF block not mapped\n");
	t->npages = 0;
	ret = t6020_map_pages(s);
	if (ret)
		return dev_err_probe(s->dev, ret, "the commit's register pages not mapped\n");
	/* The commit word is the S2R timer; the clusters' words are in "ps". */
	s->commit = s->ps_aon + T6020_S2R_TIMER;
	s->cluster = s->ps;
	return 0;
}

static const struct {
	u32 off, mask, val;
} t6020_axi2af_tunables[] = {
	{ 0x0,   0x3,        0x1 },
	{ 0xc,   0xfffff,    0xd },
	{ 0x10,  0xfffff,    0xc },
	{ 0x14,  0xfff,      0x1 },
	{ 0x18,  0xfff,      0x1 },
	{ 0x1c,  0xfff,      0x3 },
	{ 0x20,  0xfff,      0x3 },
	{ 0x24,  0xfff,      0x3 },
	{ 0x28,  0xfff,      0x3 },
	{ 0x2c,  0xfff,      0x3 },
	{ 0x108, 0x3,        0x1 },
	{ 0x10c, 0xfffff,    0xd },
	{ 0x110, 0xfffff,    0xc },
	{ 0x114, 0xfff,      0x1 },
	{ 0x118, 0xfff,      0x1 },
	{ 0x11c, 0xfff,      0x3 },
	{ 0x120, 0xfff,      0x3 },
	{ 0x124, 0xfff,      0x3 },
	{ 0x128, 0xfff,      0x3 },
	{ 0x12c, 0xfff,      0x3 },
	{ 0x400, 0xc00103ff, 0xc0010010 },
	{ 0xa00, 0x1ffffff,  0x1ffffff },
};

static int t6020_sleep_begin(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(t6020_axi2af_tunables); i++) {
		void __iomem *reg = t->axi2af + t6020_axi2af_tunables[i].off;
		u32 v = readl(reg);

		writel((v & ~t6020_axi2af_tunables[i].mask) | t6020_axi2af_tunables[i].val, reg);
	}

	t->attempt = true;
	t->committed = false;
	t->saved = false;
	t->aic_masked = false;
	t->timeouts = 0;
	t->nlowered = 0;
	t->off_on_before = 0;
	t->off_on_after = 0;
	t->asc_halted = 0;
	t->afr_lowered = 0;
	t->pcie_rc = 0;
	t->sep_gated = -ENODATA;
	t8103_sleep.aic_masked = false;
	apple_rtkit_polled_fail_stage = 0;
	apple_rtkit_polled_fail_seen = 0;
	apple_rtkit_polled_fail_ep = 0;
	apple_rtkit_polled_fail_status = 0;
	return 0;
}

/* The SoC's own refusals: nothing has been written yet. */
static int t6020_sleep_check(struct apple_sleep *s)
{
	unsigned int i, wanted = 0;

	for (i = 0; i < T6020_WAKE_WORDS; i++)
		wanted += hweight32(t6020_wanted(i));
	if (!wanted) {
		dev_err(s->dev, "refused: no wake source enabled\n");
		return -EINVAL;
	}
	return 0;
}

/* The display driver stops its coprocessor itself; its state is only reported. */
static int t6020_sleep_display_off(struct apple_sleep *s)
{
	dev_info(s->dev, "T6020: display coprocessor %s; left as it is\n",
		 s->display[0].bound ? "bound" : "unbound");
	return 0;
}

/* Reversible: the words the wake puts back that the commit does not read itself. */
static void t6020_sleep_prepare_regs(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	unsigned int i;

	for (i = 0; i < T6020_WAKE_WORDS; i++)
		t->wake_mask[i] = readl(s->wake + T6020_WAKE_MASK + 4 * i);
	t->sep = readl(t->east + T6020_EAST_SEP);
	t->saved = true;
}

static void t6020_sleep_undo_regs(struct apple_sleep *s)
{
	t6020_sleep.saved = false;
}

/* Poll (v & mask) == val; true on timeout, which the report counts */
static bool t6020_poll_us(void __iomem *reg, u32 mask, u32 val, unsigned int us)
{
	u32 v;

	return readl_poll_timeout_atomic(reg, v, (v & mask) == val, 1, us);
}

static bool t6020_poll(void __iomem *reg, u32 mask, u32 val)
{
	return t6020_poll_us(reg, mask, val, T6020_TIMEOUT_US);
}

static bool t6020_ps_is_on(void __iomem *reg)
{
	return reg && FIELD_GET(PS_ACTUAL, readl(reg));
}

/* A PS word saved, then to target 0 with AUTO_ENABLE and the flags clear, polled down */
static void t6020_ps_off(struct t6020_sleep *t, void __iomem *reg, u32 *saved)
{
	*saved = readl(reg);
	writel(*saved & ~T6020_PS_CLEAR, reg);
	t->timeouts += t6020_poll(reg, PS_ACTUAL, 0);
}

static void t6020_ps_back(void __iomem *reg, u32 old)
{
	writel(old & ~T6020_PS_BACK_MASK, reg);
}

/* How many of macOS's off words read on now */
static unsigned int t6020_macos_off_on(void)
{
	unsigned int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(t6020_macos_off); i++)
		n += t6020_ps_is_on(t6020_reg(t6020_macos_off[i]));
	return n;
}

/*
 * Every word macOS has off that is still on, to target 0 and AUTO_ENABLE clear: last to
 * first, twice, so a child goes before its parent and AUTO_ENABLE's domains (ANE, GFX)
 * gate. Never raises one. Each is kept, the first time, for the wake.
 */
static void t6020_lower_macos_off(struct t6020_sleep *t)
{
	unsigned int pass;
	int i;

	for (pass = 0; pass < 2; pass++) {
		for (i = ARRAY_SIZE(t6020_macos_off) - 1; i >= 0; i--) {
			void __iomem *reg = t6020_reg(t6020_macos_off[i]);
			u32 v = readl(reg);

			if (!(v & 0xff))
				continue;
			if (!pass && t->nlowered < T6020_LOWERED_MAX) {
				t->lowered[t->nlowered].pa = t6020_macos_off[i];
				t->lowered[t->nlowered++].val = v;
			}
			writel(v & ~T6020_PS_CLEAR, reg);
			t6020_poll_us(reg, PS_ACTUAL, 0, T6020_LOWER_US);
		}
	}
}

/*
 * C42 (DJ's T6030 full-parity lead): raise every word macOS has on at the commit that
 * Linux left off or auto-gated (parents first, two passes). Clears PS_AUTO_ENABLE and
 * sets PS_TARGET to macOS's target; polls PS_ACTUAL when macOS has actual == target.
 */
static void t6020_raise_macos_on(struct t6020_sleep *t)
{
	unsigned int pass, i;

	for (pass = 0; pass < 2; pass++) {
		for (i = 15; i < ARRAY_SIZE(t6020_macos_ps); i++) {
			u64 pa = t6020_macos_ps[i].pa;
			u32 mac = t6020_macos_ps[i].val;
			u8 mac_lo = mac & 0xff;
			void __iomem *reg;
			u32 v, nv;

			if (pa == 0x29e280000ULL || !mac_lo)
				continue;
			reg = t6020_reg(pa);
			if (!reg)
				continue;
			v = readl(reg);
			if ((v & 0xff) == mac_lo)
				continue;
			nv = (v & ~(PS_TARGET | PS_AUTO_ENABLE)) | (mac & PS_TARGET);
			writel(nv, reg);
			if ((mac_lo & 0xf0) == ((mac_lo & 0xf) << 4))
				t6020_poll_us(reg, PS_ACTUAL, mac_lo & PS_ACTUAL, T6020_LOWER_US);
		}
	}
}

/* macOS's memory-controller and late device writes, in its order */
static void t6020_replay_mem(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(t6020_macos_mem); i++) {
		void __iomem *reg = t6020_reg(t6020_macos_mem[i].pa);

		if (t6020_macos_mem[i].size == 8)
			writeq(t6020_macos_mem[i].val, reg);
		else
			writel(t6020_macos_mem[i].val, reg);
	}
}

/*
 * The commit, in the order of Aura's proven entry (psci_system_suspend, clean mode). Nothing
 * printed; timeouts and counts are kept for the report. The shared commit then arms the
 * mailbox, writes the S2R timer, masks the AIC and writes the timer again.
 */
/* The coprocessors halted, as macOS does after their idle */
static void t6020_halt_ascs(struct t6020_sleep *t)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(t6020_asc); i++) {
		if (!t6020_ps_is_on(t6020_reg(t6020_asc[i].ps))) {
			t->asc_ctrl_pre[i] = 0xee;
			continue;
		}
		t->asc_ctrl_pre[i] = readl(t6020_reg(t6020_asc[i].base + 0x44)) & 0xff;
		writel(t6020_asc[i].ctrl, t6020_reg(t6020_asc[i].base + 0x8114));
		writel(0, t6020_reg(t6020_asc[i].base + 0x44));
		dsb(sy);
		t->asc_halted |= BIT(i);
	}
}

static void t6020_sleep_commit_regs(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	unsigned int i, p, w;
	u32 v;

	t->committed = true;
	memset(t->asc_ctrl_pre, 0xdd, sizeof(t->asc_ctrl_pre));
	/* A hang in the writes below still ends in a reset. */
	apple_sleep_set_wd2(s, T6020_WDT_COMMIT_SECS);

	/* SEP quiesced first, matching Aura 130's psci_quiesce_sep (0x1000030f) */
	if (apple_sleep_enclave.stop) {
		readl_poll_timeout_atomic(t->east + T6020_EAST_SEP, v,
					  (v >> 24) == 0x10, 1000, 500000);
		writel(0x1000030f, t->east + T6020_EAST_SEP);
		dsb(sy);
		udelay(1000);
		v = readl(t->east + T6020_EAST_SEP);
		t->sep_gated = (v >> 24) != 0x10 || (v & 0xff) != 0x0f;
	}
	sleep_note(s, 0x91);
	if (!READ_ONCE(t6020_asc_late))
		t6020_halt_ascs(t);
	sleep_note(s, 0x92);
	/* AFR (unless held), then SIO without AUTO_ENABLE, its actual state following the target */
	t->afr = readl(t6020_reg(T6020_AFR));
	if (~readl(t6020_reg(T6020_MINI_AFR_HOLD)) & T6020_MINI_AFR_BITS) {
		writel(0, t6020_reg(T6020_AFR));
		t->timeouts += t6020_poll(t6020_reg(T6020_AFR), PS_ACTUAL, 0);
		t->afr_lowered = 1;
	}
	t->sio = readl(t->east + T6020_EAST_SIO);
	t->sio_cpu = readl(t->east + T6020_EAST_SIO_CPU);
	writel(t->sio & ~PS_AUTO_ENABLE, t->east + T6020_EAST_SIO);
	t->timeouts += t6020_poll(t->east + T6020_EAST_SIO, PS_ACTUAL, (t->sio & 0xf) << 4);
	if (READ_ONCE(t6020_sio_cpu_off)) {
		t6020_ps_off(t, t->east + T6020_EAST_SIO_CPU, &t->sio_cpu);
	} else {
		writel(t->sio_cpu & ~PS_AUTO_ENABLE, t->east + T6020_EAST_SIO_CPU);
		t->timeouts += t6020_poll(t->east + T6020_EAST_SIO_CPU, PS_ACTUAL,
					  (t->sio_cpu & 0xf) << 4);
	}
	sleep_note(s, 0x93);
	/* ATC: PCIe children first, then the commons */
	for (i = 0; i < ARRAY_SIZE(t6020_atc); i++)
		t6020_ps_off(t, s->ps + t6020_atc[i], &t->atc[i]);
	sleep_note(s, 0x94);
	/* The PCIe root complex's teardown, with its block still powered */
	if (t6020_ps_is_on(t->east + T6020_EAST_APCIE_GP)) {
		void __iomem *rc = t6020_reg(T6020_PCIE_RC);

		writel(0x1f0c383, rc);
		writel(0x1f0c381, rc);
		writel(0x1f0c380, rc);
		writel(0x1f0c080, rc);
		writel(1, rc + 4);
		writel(0, rc + 4);
		writel(0xc0f00010, t6020_reg(T6020_PCIE_PHY));
		dsb(sy);
		t->pcie_rc = 1;
	}
	sleep_note(s, 0x95);
	/* Always-on: the USB ports' AON words, then MSG; then PMP and PMS_SRAM */
	for (i = 0; i < ARRAY_SIZE(t6020_aon); i++)
		t6020_ps_off(t, t->mini + t6020_aon[i], &t->aon[i]);
	for (i = 0; i < ARRAY_SIZE(t6020_pmp); i++)
		t6020_ps_off(t, s->ps + t6020_pmp[i], &t->pmp[i]);
	sleep_note(s, 0x96);
	/* Every other word macOS has off, and optionally every word macOS has on */
	t->off_on_before = t6020_macos_off_on();
	t6020_lower_macos_off(t);
	if (READ_ONCE(t6020_raise_on))
		t6020_raise_macos_on(t);
	t->off_on_after = t6020_macos_off_on();
	dsb(sy);
	sleep_note(s, 0x97);
	/* The fabric's auto-PM floor, macOS's value at its sleep entry */
	t->fabric[0] = readl(s->ps + T6020_PS_FABRIC);
	t->fabric[1] = readl(t->east + T6020_EAST_FABRIC0);
	t->fabric[2] = readl(t->east + T6020_EAST_FABRIC1);
	writel(T6020_FABRIC_VAL, s->ps + T6020_PS_FABRIC);
	writel(T6020_FABRIC_VAL, t->east + T6020_EAST_FABRIC0);
	writel(T6020_FABRIC_VAL, t->east + T6020_EAST_FABRIC1);

	sleep_note(s, 0x98);
	/* The wake mask: valid & ~enabled, as macOS writes it, the latched sources cleared */
	for (i = 0; i < T6020_WAKE_WORDS; i++) {
		u32 mask = t6020_wake_valid[i] & ~t6020_wanted(i);

		/* GH-5 C30: Aura 130 leaves iBoot's mask and the latched status alone */
		if (!READ_ONCE(t6020_wake_mask_write))
			mask = readl(s->wake + T6020_WAKE_MASK + 4 * i);
		else
			writel(mask, s->wake + T6020_WAKE_MASK + 4 * i);
		s->wake_armed[i] = t6020_wake_valid[i] & ~mask;
	}
	for (i = 0; i < T6020_WAKE_WORDS; i++) {
		v = readl(s->wake + T6020_WAKE_STATUS + 4 * i);
		t->wake_entry[i] = v;
		if (READ_ONCE(t6020_wake_mask_write))
			writel(v, s->wake + T6020_WAKE_STATUS + 4 * i);
	}

	sleep_note(s, 0x99);
	/* The complexes: P0, P1, ANE, display, AVE to target 0 (the last two polled), then E */
	for (i = 0; i < ARRAY_SIZE(t6020_clusters); i++) {
		t->cluster[i] = readl(s->ps + t6020_clusters[i]);
		writel(t->cluster[i] & ~PS_TARGET, s->ps + t6020_clusters[i]);
		if (i >= 3)
			t->timeouts += t6020_poll(s->ps + t6020_clusters[i], T6020_CLUSTER_BUSY, 0);
	}
	t->cluster_e = readl(s->ps + T6020_CLUSTER_E);
	writel(t->cluster_e & ~PS_TARGET, s->ps + T6020_CLUSTER_E);

	sleep_note(s, 0x9a);
	/* The clocks: the five ClkGen-SOC words parked, then the PLL off (mode 3) */
	for (i = 0; i < ARRAY_SIZE(t6020_clkgen); i++) {
		void __iomem *reg = t->clkgen + t6020_clkgen[i];

		t->clkgen_val[i] = readl(reg);
		writel((t->clkgen_val[i] & 0x70ffffff) | BIT(31), reg);
		t->timeouts += t6020_poll(reg, BIT(30), 0);
	}
	t->pll_val = readl(t->pll);
	writel((t->pll_val & ~0x38) | (3 << 3), t->pll);
	writel(readl(t->pll) | 2, t->pll);
	writel(readl(t->pll) & ~1, t->pll);
	t->timeouts += t6020_poll(t->pll, BIT(31), 0);

	sleep_note(s, 0x9b);
	/* The AMCC errors a sleeping DRAM raises, disabled */
	for (i = 0; i < T6020_AMCC_N; i++)
		for (p = 0; p < T6020_AMCC_PLANES; p++) {
			for (w = 0; w < 2; w++)
				t->amcc[i][p][w] = readl(t6020_reg(T6020_AMCC(i, p, w)));
			writel(t->amcc[i][p][0] & ~T6020_AMCC_DSID_AGE_OUT,
			       t6020_reg(T6020_AMCC(i, p, 0)));
			writel(t->amcc[i][p][1] & ~T6020_AMCC_UNEXP_RT_HIT,
			       t6020_reg(T6020_AMCC(i, p, 1)));
		}

	t->saved = true;
	if (READ_ONCE(t6020_asc_late))
		t6020_halt_ascs(t);

	sleep_note(s, 0x9d);
	apple_sleep_set_wd2(s, T6020_WDT_COMMIT_SECS);
	dsb(sy);
}

/*
 * Last before the timer, after the shared commit has cleaned the kernel image, the mailbox
 * and the stack to the PoC: macOS's memory-controller drain and late writes, in its order.
 * No cache maintenance may follow them (the clean of the whole image after the drain held the
 * boot core, GH-5 C4/C5); Aura's entry, too, has only the timer after them.
 */
/*
 * Bring-up (C47): compact commit-point telemetry to non-colliding PMU legacy scratch bytes
 * (avoids 0x6004, 0x600f, 0x6010, 0x601d..0x601f, 0x6020, 0x6027):
 *   0x6005: 0xc7 marker
 *   0x6006: t->timeouts (capped 255)
 *   0x6007: flags (sep_gated<<7 | enclave<<6 | afr_lowered<<5 | pcie_rc<<4 | asc_halted&0xf)
 *   0x6008: t->off_on_after
 *   0x6009: (u8)s->cpus_stop_ret
 *   0x600a: pend (armed wake sources already latched at entry)
 *   0x600b: final SIO_CPU low byte
 *   0x600c: final SEP low byte
 *   0x600d: final SEP high byte (bits 31:24)
 *   0x600e: initial SIO_CPU low byte (before commit_regs)
 *   0x6011..0x6013: apple_sleep_coprocs[0..2] stop status (0xff unused, 0x00 !stopped,
 *     0x01 stopped & ret==0, 0x80|(-ret & 0x7f) if stop_ret != 0)
 *   0x6014..0x6017: apple_rtkit_sleep_idle_polled last failure (stage, seen, ep, status)
 *   0x6019..0x601c: pre-halt ASC_CPU_CONTROL (+0x44) low byte for GFX, ANS, SIO, PMP (0xee if PS off)
 *   0x6021: toggles (wake_mask|replay<<1|raise_on<<2|sio_cpu_off<<3|smc_defer<<4)
 *   0x6022..0x6023: wake_mask[0] byte 0 and byte 3 read back from HW
 *   0x6024: final SIO low byte
 *   0x6025..0x6026: final CLUSTER_E and CLUSTER_P0 low bytes
 */
static void t6020_commit_telemetry(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	unsigned int i, pend = 0;
	u32 sep_now = readl(t->east + T6020_EAST_SEP);
	u32 wm0 = readl(s->wake + T6020_WAKE_MASK);

	if (!sleep_notes_on(s))
		return;
	for (i = 0; i < T6020_WAKE_WORDS; i++)
		pend += hweight32(t->wake_entry[i] & s->wake_armed[i]);

	sleep_pmu_write(s, 0x6005, 0xc7);
	sleep_pmu_write(s, 0x6006, min_t(u32, t->timeouts, 0xff));
	sleep_pmu_write(s, 0x6007, (t->sep_gated ? 0x80 : 0) |
				   (apple_sleep_enclave.stop ? 0x40 : 0) |
				   (t->afr_lowered ? 0x20 : 0) |
				   (t->pcie_rc ? 0x10 : 0) |
				   (t->asc_halted & 0xf));
	sleep_pmu_write(s, 0x6008, min_t(u32, t->off_on_after, 0xff));
	sleep_pmu_write(s, 0x6009, (u8)s->cpus_stop_ret);
	sleep_pmu_write(s, 0x600a, min(pend, 255U));
	sleep_pmu_write(s, 0x600b, readl(t->east + T6020_EAST_SIO_CPU) & 0xff);
	sleep_pmu_write(s, 0x600c, sep_now & 0xff);
	sleep_pmu_write(s, 0x600d, (sep_now >> 24) & 0xff);
	sleep_pmu_write(s, 0x600e, t->sio_cpu & 0xff);

	for (i = 0; i < 3; i++) {
		u8 v = 0xff;

		if (i < SLEEP_COPROCS && apple_sleep_coprocs[i].dev &&
		    apple_sleep_coprocs[i].ready) {
			int r = apple_sleep_coprocs[i].stop_ret;

			if (r)
				v = 0x80 | ((u8)(-r) & 0x7f);
			else
				v = apple_sleep_coprocs[i].stopped ? 0x01 : 0x00;
		}
		sleep_pmu_write(s, 0x6011 + i, v);
	}
	sleep_pmu_write(s, 0x6014, apple_rtkit_polled_fail_stage);
	sleep_pmu_write(s, 0x6015, apple_rtkit_polled_fail_seen);
	sleep_pmu_write(s, 0x6016, apple_rtkit_polled_fail_ep);
	sleep_pmu_write(s, 0x6017, apple_rtkit_polled_fail_status);
	sleep_note_at(s, 4, apple_rtkit_polled_fail_stage ?:
		      (apple_sleep_coprocs[1].stopped ? 0xaa : 0xbb));
	sleep_note_at(s, 5, apple_rtkit_polled_fail_seen);
	sleep_note_at(s, 6, apple_rtkit_polled_fail_ep);
	sleep_note_at(s, 7, apple_rtkit_polled_fail_status);
	for (i = 0; i < ARRAY_SIZE(t6020_asc) && i < 4; i++)
		sleep_pmu_write(s, 0x6019 + i, t->asc_ctrl_pre[i]);

	sleep_pmu_write(s, 0x6021, (READ_ONCE(t6020_wake_mask_write) ? 0x01 : 0) |
				   (READ_ONCE(t6020_replay) ? 0x02 : 0) |
				   (READ_ONCE(t6020_raise_on) ? 0x04 : 0) |
				   (READ_ONCE(t6020_sio_cpu_off) ? 0x08 : 0) |
				   (apple_sleep_smc_defer_notice() ? 0x10 : 0));
	sleep_pmu_write(s, 0x6022, wm0 & 0xff);
	sleep_pmu_write(s, 0x6023, (wm0 >> 24) & 0xff);
	sleep_pmu_write(s, 0x6024, readl(t->east + T6020_EAST_SIO) & 0xff);
	sleep_pmu_write(s, 0x6025, readl(s->ps + T6020_CLUSTER_E) & 0xff);
	sleep_pmu_write(s, 0x6026, readl(s->ps + T6020_CLUSTER_P0) & 0xff);
}

static void t6020_pre_commit(struct apple_sleep *s)
{
	t8103_pre_commit(s);
	t6020_commit_telemetry(s);
	sleep_note(s, 0xb8);
	if (READ_ONCE(t6020_replay))
		t6020_replay_mem();
}

/* After the timer and the AIC's mask, the timer once more, as macOS writes it again then */
static void t6020_post_timer(struct apple_sleep *s)
{
	/* Aura 130 (psci_ctl[5] bit 5): about 0.52 ms between the mask and the second write */
	udelay(520);
	dsb(sy);
	writel(1, s->commit);
}

/* The wake, on the boot core with the AIC restored, before any driver resumes: Aura's undo */
static void t6020_sleep_wake(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;
	unsigned int i, p, w;
	int j;

	sleep_note(s, 0xa0);
	writel(t->fabric[0] & ~T6020_PS_BACK_MASK, s->ps + T6020_PS_FABRIC);
	writel(t->fabric[1] & ~T6020_PS_BACK_MASK, t->east + T6020_EAST_FABRIC0);
	writel(t->fabric[2] & ~T6020_PS_BACK_MASK, t->east + T6020_EAST_FABRIC1);
	for (j = ARRAY_SIZE(t6020_pmp) - 1; j >= 0; j--)
		t6020_ps_back(s->ps + t6020_pmp[j], t->pmp[j]);
	for (j = ARRAY_SIZE(t6020_aon) - 1; j >= 0; j--)
		t6020_ps_back(t->mini + t6020_aon[j], t->aon[j]);
	for (j = ARRAY_SIZE(t6020_atc) - 1; j >= 0; j--)
		t6020_ps_back(s->ps + t6020_atc[j], t->atc[j]);

	/* The clocks as they were: the PLL, then the muxes, last first */
	writel(t->pll_val, t->pll);
	for (j = ARRAY_SIZE(t6020_clkgen) - 1; j >= 0; j--)
		writel(t->clkgen_val[j], t->clkgen + t6020_clkgen[j]);

	/* The complexes: E, then the others */
	writel(t->cluster_e, s->ps + T6020_CLUSTER_E);
	for (i = 0; i < ARRAY_SIZE(t6020_clusters); i++)
		writel(t->cluster[i], s->ps + t6020_clusters[i]);

	/* SIO, AFR and SEP as they were */
	writel(t->sio_cpu, t->east + T6020_EAST_SIO_CPU);
	writel(t->sio, t->east + T6020_EAST_SIO);
	writel(t->afr, t6020_reg(T6020_AFR));
	if (apple_sleep_enclave.stop)
		writel((readl(t->east + T6020_EAST_SEP) & ~0x0f000700U) | (0xfU << 24) | BIT(9),
		       t->east + T6020_EAST_SEP);

	/* The words macOS has off, back as they were, parents first */
	for (j = t->nlowered - 1; j >= 0; j--) {
		void __iomem *reg = t6020_reg(t->lowered[j].pa);
		u32 v = t->lowered[j].val & ~T6020_PS_BACK_MASK;

		writel(v, reg);
		if (v & PS_TARGET)
			t->timeouts += t6020_poll_us(reg, PS_ACTUAL, (v & PS_TARGET) << 4,
						     T6020_LOWER_US);
	}
	t->nlowered = 0;

	for (i = 0; i < T6020_AMCC_N; i++)
		for (p = 0; p < T6020_AMCC_PLANES; p++)
			for (w = 0; w < 2; w++)
				writel(t->amcc[i][p][w], t6020_reg(T6020_AMCC(i, p, w)));

	/* What woke the SoC, for the report; then the wake mask as it was */
	for (i = 0; i < T6020_WAKE_WORDS; i++)
		s->wake_status[i] = readl(s->wake + T6020_WAKE_STATUS + 4 * i);
	for (i = 0; i < T6020_WAKE_WORDS; i++)
		writel(t->wake_mask[i], s->wake + T6020_WAKE_MASK + 4 * i);
	s->pins_lost = s->pins_saved_valid;
	apple_sleep_restore_pins();
	sleep_note(s, 0xa1);
	/* Device resume can take a while: the watchdog until .end puts apple_wdt's back. */
	apple_sleep_set_wd2(s, T6020_WDT_RESUME_SECS);
}

static void t6020_sleep_finish(struct apple_sleep *s)
{
	struct t6020_sleep *t = &t6020_sleep;

	if (!t->attempt)
		return;
	t->attempt = false;
	if (!t->committed)
		return;
	dev_info(s->dev, "T6020: wake status at entry %08x %08x %08x %08x %08x, SEP gate %d, timeouts %u\n",
		 t->wake_entry[0], t->wake_entry[1], t->wake_entry[2], t->wake_entry[3],
		 t->wake_entry[4], t->sep_gated, t->timeouts);
	dev_info(s->dev, "T6020: macOS-off words on %u before the pass, %u after; coprocessors halted %#x, AFR %s, PCIe RC %s\n",
		 t->off_on_before, t->off_on_after, t->asc_halted,
		 t->afr_lowered ? "lowered" : "held", t->pcie_rc ? "torn down" : "already off");
	dev_info(s->dev, "T6020: wake status %08x %08x %08x %08x %08x\n", s->wake_status[0],
		 s->wake_status[1], s->wake_status[2], s->wake_status[3], s->wake_status[4]);
}

static bool t6020_sleep_cpu_valid(u64 mpidr)
{
	/* E 0.0.0.n, P0 0.1.1.n, P1 0.1.2.n (aff2.aff1.aff0): MPIDR 0x0-0x3, 0x10100-3, 0x10200-1 */
	unsigned int cluster = MPIDR_AFFINITY_LEVEL(mpidr, 1);

	return !(mpidr & ~MPIDR_HWID_BITMASK) && !MPIDR_AFFINITY_LEVEL(mpidr, 3) &&
	       cluster <= 2 && MPIDR_AFFINITY_LEVEL(mpidr, 2) == !!cluster;
}

/* Every cache level cleaned and invalidated by set/way, as Aura's dcsw_op_all(DCSW_OP_DCCISW) */
static void t6020_dcsw_all(void)
{
	u64 clidr = read_sysreg(clidr_el1);
	unsigned int loc = (clidr >> 24) & 7, level;

	for (level = 0; level < loc; level++) {
		unsigned int ctype = (clidr >> (3 * level)) & 7, ls, ways, sets, wshift, w, st;
		u64 ccsidr;

		if (ctype < 2)
			continue;
		write_sysreg(level << 1, csselr_el1);
		isb();
		ccsidr = read_sysreg(ccsidr_el1);
		ls = (ccsidr & 7) + 4;
		ways = (ccsidr >> 3) & 0x3ff;
		sets = (ccsidr >> 13) & 0x7fff;
		wshift = ways ? __builtin_clz(ways) : 0;
		for (w = 0; w <= ways; w++)
			for (st = 0; st <= sets; st++)
				asm volatile("dc cisw, %0" :: "r"(((u64)w << wshift) | ((u64)st << ls) |
								 (level << 1)) : "memory");
	}
	dsb(sy);
	isb();
}

/*
 * Each core's last WFI as in Aura 130's (cpu_sleep_deep_extra, psci_ctl[5] bit 4): the EL1 timers
 * off too (a pending one, even masked, aborts the power down; with VHE the shared arm reaches
 * only the EL2 pair), and IRQ/FIQ_MODE 2 on the secondaries, 0 on the boot core so its wake
 * sources stay routed. The rest is t8103_deep_wfi_arm's.
 */
static void t6020_deep_wfi_arm(void)
{
	u64 mpidr = read_cpuid_mpidr() & MPIDR_HWID_BITMASK;
	bool boot = mpidr == READ_ONCE(t8142_boot_mpidr);
	/*
	 * Aura 130's edge hold (smp130.c): the last core of each cluster (the boot core in E; the
	 * highest, core 2, in each 3-core P cluster) sets the ACC deep-sleep bits after a 3 ms wait
	 * for the others; the others sleep without them (cpu_sleep_no_acc). Every core, the boot
	 * core too, has IRQ/FIQ_MODE 2 (deep_extra through cpu_sleep(true): R56A woke that way).
	 */
	bool last = boot || (MPIDR_AFFINITY_LEVEL(mpidr, 2) && MPIDR_AFFINITY_LEVEL(mpidr, 0) == 2);
	u64 cyc = read_sysreg_s(T8103_CYC_OVRD), acc = read_sysreg_s(T8103_ACC_OVRD);

	cyc &= ~(T8103_CYC_WFI_MODE | T8103_CYC_IRQ_MODE | T8103_CYC_FIQ_MODE);
	cyc |= FIELD_PREP(T8103_CYC_WFI_MODE, 3) | T8103_CYC_DISABLE_WFI_RET;
	if (!boot)
		cyc |= FIELD_PREP(T8103_CYC_IRQ_MODE, 2) | FIELD_PREP(T8103_CYC_FIQ_MODE, 2);
	write_sysreg_s(0, T8103_PMCR0);
	if (last) {
		if (!boot)
			mdelay(3);
		acc &= ~(T8103_ACC_PWR_DN_SRM | T8103_ACC_DIS_L2_FLUSH | T8103_ACC_TRAIN_DOWN_LINK |
			 T8103_ACC_POWER_DOWN_CPM);
		acc |= FIELD_PREP(T8103_ACC_PWR_DN_SRM, 3) | FIELD_PREP(T8103_ACC_DIS_L2_FLUSH, 2) |
		       FIELD_PREP(T8103_ACC_TRAIN_DOWN_LINK, 3) | FIELD_PREP(T8103_ACC_POWER_DOWN_CPM, 3) |
		       T8103_ACC_DISABLE_PIO_ON_WFI | T8103_ACC_DEEP_SLEEP;
	}
	/* The set/way ops reach the L2 only with HID4's block cleared */
	if (mpidr & SLEEP_MPIDR_P_CORE)
		write_sysreg_s(read_sysreg_s(SLEEP_SYS_HID4) & ~SLEEP_HID4_DISABLE_DC_SW_L2, SLEEP_SYS_HID4);
	else
		write_sysreg_s(read_sysreg_s(SLEEP_SYS_EHID4) & ~SLEEP_HID4_DISABLE_DC_SW_L2, SLEEP_SYS_EHID4);
	isb();
	t6020_dcsw_all();
	t8103_cpu_off(cyc, acc);
	unreachable();
}

static const struct apple_sleep_ops t6020_sleep_ops = {
	.deep_wfi_arm = t6020_deep_wfi_arm,
	.resume = t8103_resume_stub,
	.aic_mask_all = t8103_aic_mask_all,
	.aic_ack = aic_sleep_ack,
	.aic_restore = t8103_aic_restore,
	.map_regs = t6020_sleep_map_regs,
	.begin = t6020_sleep_begin,
	.pre_commit = t6020_pre_commit,
	.post_timer = t6020_post_timer,
	.check = t6020_sleep_check,
	.display_off = t6020_sleep_display_off,
	.prepare_regs = t6020_sleep_prepare_regs,
	.undo_regs = t6020_sleep_undo_regs,
	.commit_regs = t6020_sleep_commit_regs,
	.wake = t6020_sleep_wake,
	.finish = t6020_sleep_finish,
	.cpu_prepare = t8103_sleep_cpu_prepare,
	.cpu_restore = t8103_sleep_cpu_restore,
};

static const struct apple_sleep_soc t6020_sleep_soc = {
	.ops = &t6020_sleep_ops,
	.early_context = true,
	/*
	 * No early_cpu_wfi: the parked cores stay in their retention WFI until after the timer and
	 * go deep with the boot core then, as Aura's proven entry (PSCI_S2R_LATEREL, XNU's
	 * arm64_stall_sleep order). Sent deep before the commit, the entry never completed and the
	 * commit's WD2 reset the SoC (GH-5 C9).
	 */
	.boot_wfi_delay_ms = 10,
	.own_wake = true,
	.wdt_wd1 = true,
	.hid4_unblock = true,
	/*
	 * WKTP, slpa and the AP idle notice go out at the commit, after the peers stop, never in
	 * a sleep that is refused or a pm_test run: the SMC takes the storage down on slpa, and a
	 * running kernel cannot bring it back (GH-5 s2idle step 7, 2026-10-22; M series).
	 */
	.smc_gen1_keys = true,
	.untested = true,
	/* The PMU (Maverick) is USID 0xb on nub-spmi0; 0x6027, the legacy scratch, outlives a reset */
	.pmu_usid = 0xb,
	.pmu_note_mirror = 0x6027,
	.boot_mpidr = 0x0,
	.cpu_count = 10,
	/* The cluster is MPIDR's level 1; start bits 4 * cluster + core */
	.cpu_cluster_affinity = 1,
	.cpu_clusters = 3,
	.cpu_cores_per_cluster = 4,
	.cpu_start_stride = 4,
	.cpu_valid = t6020_sleep_cpu_valid,
	.cluster_cpu = { T6020_CLUSTER_E, T6020_CLUSTER_P0, T6020_CLUSTER_P1 },
	.ncluster_cpu = 3,
	.ndisp = 1,
	.wake_mask = T6020_WAKE_MASK,
	.wake_status = T6020_WAKE_STATUS,
	.wake_words = T6020_WAKE_WORDS,
};
