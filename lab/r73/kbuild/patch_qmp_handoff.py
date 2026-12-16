#!/usr/bin/env python3
"""R73: msm_qmp adopts a QMP link the previous (stock) kernel already negotiated.

After the EL1 handoff the TME edge descriptor still shows link UP/acked and the
channel CONNECTED on both sides. The stock driver path re-initialises the mcore
side (link_state_ack=DOWN, ch DISCONNECTED) and waits for the remote to ack again,
but the remote only acks *changes* of our link_state (UP -> UP is none), so the
negotiation never completes ("RX int without negotiation ack", tmecom -11).

With handoff_adopt (default on) and the edge label matching handoff_adopt_edges
(default "tme"), a LINK_DISCONNECTED mbox whose descriptor shows a live link is
taken over as is: LINK_CONNECTED, and CHANNEL_CONNECTED if both channel states
are connected and acked. A stale message left in the ucore mailbox is dropped.
usage: patch_qmp_handoff.py <msm_qmp.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'handoff_adopt' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('''static void __qmp_rx_worker(struct qmp_mbox *mbox)
{''', '''static bool qmp_handoff_adopt = true;
module_param_named(handoff_adopt, qmp_handoff_adopt, bool, 0644);
MODULE_PARM_DESC(handoff_adopt, "Adopt a QMP link negotiated by the previous kernel");
static char *qmp_handoff_adopt_edges = "tme";
module_param_named(handoff_adopt_edges, qmp_handoff_adopt_edges, charp, 0444);
MODULE_PARM_DESC(handoff_adopt_edges, "Comma separated edge labels eligible for adoption");

static bool qmp_handoff_edge_match(const char *name)
{
	const char *p = qmp_handoff_adopt_edges;
	size_t n;

	if (!name || !p)
		return false;
	n = strlen(name);
	while (*p) {
		const char *e = strchrnul(p, ',');

		if ((size_t)(e - p) == n && !strncmp(p, name, n))
			return true;
		p = *e ? e + 1 : e;
	}
	return false;
}

/* Called with state_lock held in LINK_DISCONNECTED. Returns true if adopted. */
static bool qmp_handoff_try_adopt(struct qmp_mbox *mbox, const struct mbox_desc *desc)
{
	struct qmp_device *mdev = mbox->mdev;
	bool ch_live;
	u32 stale;

	pr_warn("R73_QMP %s desc magic=%#x ver=%u feat=%#x ucore link=%#x/%#x ch=%#x/%#x mbox=%u@%#x mcore link=%#x/%#x ch=%#x/%#x mbox=%u@%#x\\n",
		mdev->name ? mdev->name : "?", desc->magic, desc->version, desc->features,
		desc->ucore.link_state, desc->ucore.link_state_ack,
		desc->ucore.ch_state, desc->ucore.ch_state_ack,
		desc->ucore.mailbox_size, desc->ucore.mailbox_offset,
		desc->mcore.link_state, desc->mcore.link_state_ack,
		desc->mcore.ch_state, desc->mcore.ch_state_ack,
		desc->mcore.mailbox_size, desc->mcore.mailbox_offset);
	if (!qmp_handoff_adopt || !qmp_handoff_edge_match(mdev->name))
		return false;
	if (desc->ucore.link_state != QMP_MBOX_LINK_UP ||
	    desc->ucore.link_state_ack != QMP_MBOX_LINK_UP ||
	    desc->mcore.link_state != QMP_MBOX_LINK_UP ||
	    desc->mcore.link_state_ack != QMP_MBOX_LINK_UP ||
	    !desc->ucore.mailbox_size || !desc->mcore.mailbox_size)
		return false;

	mbox->version.version = desc->version;
	mbox->version.features = desc->features;
	mbox->mcore_mbox_size = desc->mcore.mailbox_size;
	mbox->mcore_mbox_offset = desc->mcore.mailbox_offset;
	mbox->rx_pkt.data = kzalloc(desc->ucore.mailbox_size, GFP_KERNEL);
	if (!mbox->rx_pkt.data)
		return false;

	stale = ioread32(mbox->desc + desc->ucore.mailbox_offset);
	if (stale) {
		/* A reply addressed to the previous kernel: consume and drop it. */
		iowrite32(0, mbox->desc + desc->ucore.mailbox_offset);
		send_irq(mdev);
	}
	ch_live = desc->ucore.ch_state == QMP_MBOX_CH_CONNECTED &&
		  desc->ucore.ch_state_ack == QMP_MBOX_CH_CONNECTED &&
		  desc->mcore.ch_state == QMP_MBOX_CH_CONNECTED &&
		  desc->mcore.ch_state_ack == QMP_MBOX_CH_CONNECTED;
	mbox->local_state = ch_live ? CHANNEL_CONNECTED : LINK_CONNECTED;
	complete_all(&mbox->link_complete);
	if (ch_live)
		complete_all(&mbox->ch_complete);
	pr_warn("R73_QMP %s handoff: adopted live link, channel %s, stale_rx_len=%u tx_len=%u\\n",
		mdev->name, ch_live ? "connected" : "not connected", stale,
		ioread32(mbox->desc + desc->mcore.mailbox_offset));
	return true;
}

static void __qmp_rx_worker(struct qmp_mbox *mbox)
{''')

rep('''	switch (mbox->local_state) {
	case LINK_DISCONNECTED:
		mbox->version.version = desc.version;''', '''	switch (mbox->local_state) {
	case LINK_DISCONNECTED:
		if (qmp_handoff_try_adopt(mbox, &desc))
			break;
		mbox->version.version = desc.version;''')

open(p, 'w').write(s)
print('patched', p)
