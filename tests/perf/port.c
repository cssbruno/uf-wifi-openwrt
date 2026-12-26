// SPDX-License-Identifier: GPL-2.0-only
/* Two Ethernet ports for the forwarding benchmark, "lan1" and "pon0". They
 * receive like the board's drivers and free what they send. Writing a request
 * to /proc/uf-bench/<port> builds the frames, and then times one receive poll
 * with everything that the kernel does with those frames. Reading returns what
 * left through that port. Never part of an image. */
#include <linux/etherdevice.h>
#include <linux/ip.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/tcp.h>
#include <net/checksum.h>
#include <net/ip.h>
#include "uf_bench.h"

struct port {
	struct net_device *dev;
	struct napi_struct napi;
	struct sk_buff_head queue;
	struct uf_bench_result result;
	bool keep;
	/* The memory behind a single frame, as the device wrote it. */
	u8 memory[UF_BENCH_FRAME + 256];
};

static struct net_device *ports[2];

/* The device sees what a driver writes back, and else the old memory. */
static noinline void port_keep(struct port *p, struct sk_buff *skb)
{
	struct port *in = netdev_priv(ports[p->dev == ports[0]]);
	u32 len = min_t(u32, skb->len, UF_BENCH_FRAME), n = min(skb_written(skb), len);

	p->result.written = n;
	skb_copy_bits(skb, 0, p->result.last, n);
	if (n < len)
		memcpy(p->result.last + n, in->memory + skb_headroom(skb) + n, len - n);
}

static netdev_tx_t port_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct port *p = netdev_priv(dev);

	p->result.frames++;
	p->result.bytes += skb->len;
	/* Only a single frame is kept, so that a batch does not pay for it. */
	if (p->keep)
		port_keep(p, skb);
	dev_consume_skb_any(skb);
	return NETDEV_TX_OK;
}

static int port_poll(struct napi_struct *napi, int budget)
{
	struct port *p = container_of(napi, struct port, napi);
	struct sk_buff *skb;
	int done = 0;

	while (done < budget && (skb = __skb_dequeue(&p->queue))) {
		skb->protocol = eth_type_trans(skb, p->dev);
		/* The GPON driver delivers its frames directly. */
		if (p->dev == ports[1])
			netif_receive_skb_core(skb);
		else
			napi_gro_receive(napi, skb);
		done++;
	}
	if (done < budget)
		napi_complete_done(napi, done);
	return done;
}

/* Consecutive segments of one connection, with correct checksums. */
static struct sk_buff *port_frame(struct port *p, const struct uf_bench_request *r, u32 len, u32 i)
{
	struct sk_buff *skb = napi_alloc_skb(&p->napi, 2048);
	struct tcphdr *th;
	struct iphdr *ip;
	u32 size;

	if (!skb)
		return NULL;
	skb_put_data(skb, r->frame, len);
	ip = (void *)(skb->data + r->ip);
	th = (void *)(ip + 1);
	size = ntohs(ip->tot_len) - sizeof(*ip);
	ip->id = htons(i);
	ip->check = 0;
	ip->check = ip_fast_csum(ip, 5);
	th->seq = htonl(ntohl(th->seq) + i * (size - sizeof(*th)));
	th->check = 0;
	th->check = csum_tcpudp_magic(ip->saddr, ip->daddr, size, IPPROTO_TCP, csum_partial(th, size, 0));
	/* As the Ethernet driver marks what its ring received. */
	skb->ring_frame = 1;
	memcpy(p->memory, skb->head, min_t(u32, skb_headroom(skb) + len, sizeof(p->memory)));
	return skb;
}

static ssize_t port_write(struct file *file, const char __user *from, size_t n, loff_t *pos)
{
	struct port *p = netdev_priv(pde_data(file_inode(file)));
	static struct uf_bench_request r;
	const u32 head = offsetof(struct uf_bench_request, frame);
	ktime_t start;
	u32 i;

	if (n <= head || n > sizeof(r) || copy_from_user(&r, from, n))
		return -EINVAL;
	n -= head;
	if (!r.count || r.count > NAPI_POLL_WEIGHT / 2 || r.ip > 32 || n < r.ip + 40)
		return -EINVAL;
	for (i = 0; i < r.count; i++) {
		struct sk_buff *skb = port_frame(p, &r, n, i);

		if (!skb) {
			__skb_queue_purge(&p->queue);
			return -ENOMEM;
		}
		__skb_queue_tail(&p->queue, skb);
	}
	for (i = 0; i < ARRAY_SIZE(ports); i++) {
		struct port *out = netdev_priv(ports[i]);

		memset(&out->result, 0, sizeof(out->result));
		out->keep = r.count == 1;
	}
	start = ktime_get();
	local_bh_disable();
	napi_schedule(&p->napi);
	local_bh_enable();
	p->result.ns = ktime_to_ns(ktime_sub(ktime_get(), start));
	return head + n;
}

static ssize_t port_read(struct file *file, char __user *to, size_t n, loff_t *pos)
{
	struct port *p = netdev_priv(pde_data(file_inode(file)));

	n = min(n, sizeof(p->result));
	return copy_to_user(to, &p->result, n) ? -EFAULT : n;
}

static const struct proc_ops port_files = {
	.proc_read = port_read,
	.proc_write = port_write,
	.proc_lseek = noop_llseek,
};

static int port_open(struct net_device *dev)
{
	napi_enable(&((struct port *)netdev_priv(dev))->napi);
	return 0;
}

static int port_stop(struct net_device *dev)
{
	napi_disable(&((struct port *)netdev_priv(dev))->napi);
	return 0;
}

static const struct net_device_ops port_ops = {
	.ndo_open = port_open,
	.ndo_stop = port_stop,
	.ndo_start_xmit = port_xmit,
	.ndo_set_mac_address = eth_mac_addr,
};

static int __init port_init(void)
{
	struct proc_dir_entry *folder = proc_mkdir("uf-bench", NULL);
	int i, err;

	for (i = 0; i < ARRAY_SIZE(ports); i++) {
		struct net_device *dev = alloc_etherdev(sizeof(struct port));
		struct port *p;

		if (!dev)
			return -ENOMEM;
		p = netdev_priv(dev);
		p->dev = dev;
		__skb_queue_head_init(&p->queue);
		strscpy(dev->name, i ? "pon0" : "lan1");
		eth_hw_addr_random(dev);
		dev->netdev_ops = &port_ops;
		/* The GPON link has no queue. "lan1" has one, like eth0 below the
		 * real LAN ports. */
		if (i)
			dev->priv_flags |= IFF_NO_QUEUE;
		netif_napi_add(dev, &p->napi, port_poll);
		err = register_netdev(dev);
		if (err)
			return err;
		ports[i] = dev;
		if (!proc_create_data(dev->name, 0600, folder, &port_files, dev))
			return -ENOMEM;
	}
	return 0;
}
device_initcall(port_init);
