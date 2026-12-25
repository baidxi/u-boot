// SPDX-License-Identifier: GPL-2.0+
/*
 * (C) Copyright 2017
 *
 * Eddie Cai <eddie.cai.linux@gmail.com>
 */
#include <command.h>
#include <config.h>
#include <env.h>
#include <errno.h>
#include <log.h>
#include <malloc.h>
#include <memalign.h>
#include <part.h>
#include <linux/usb/ch9.h>
#include <linux/usb/gadget.h>
#include <linux/usb/composite.h>
#include <linux/compiler.h>
#include <g_dnl.h>
#include <asm/arch-rockchip/f_rockusb.h>

/*
 * Flash geometry reported to Rockchip tools in K_FW_READ_FLASH_INFO.
 * On eMMC the block size is 1024 sectors and the page size is 4 sectors,
 * matching the values used by Rockchip's rockusb implementation.
 */
#define ROCKCHIP_FLASH_BLOCK_SIZE	1024
#define ROCKCHIP_FLASH_PAGE_SIZE	4

/* Test unit ready returns the max block transfer hint in the CSW residue */
#define ROCKUSB_TUR_MAX_XFER		0x06

/* Media types for K_FW_GET_STORAGE_MEDIA (Rockchip bootdev flags) */
#define ROCKUSB_MEDIA_UNKNOWN		0
#define ROCKUSB_MEDIA_NAND		(1 << 0)
#define ROCKUSB_MEDIA_EMMC		(1 << 1)
#define ROCKUSB_MEDIA_SD0		(1 << 2)
#define ROCKUSB_MEDIA_SPI_NOR		(1 << 4)
#define ROCKUSB_MEDIA_SPI_NAND		(1 << 5)
#define ROCKUSB_MEDIA_SATA		(1 << 10)
#define ROCKUSB_MEDIA_PCIE		(1 << 11)

struct rk_flash_info {
	u32	flash_size;
	u16	block_size;
	u8	page_size;
	u8	ecc_bits;
	u8	access_time;
	u8	manufacturer;
	u8	flash_mask;
} __packed;

static inline struct f_rockusb *func_to_rockusb(struct usb_function *f)
{
	return container_of(f, struct f_rockusb, usb_function);
}

static struct usb_endpoint_descriptor fs_ep_in = {
	.bLength            = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType    = USB_DT_ENDPOINT,
	.bEndpointAddress   = USB_DIR_IN,
	.bmAttributes       = USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize     = cpu_to_le16(64),
};

static struct usb_endpoint_descriptor fs_ep_out = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DIR_OUT,
	.bmAttributes		= USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize		= cpu_to_le16(64),
};

static struct usb_endpoint_descriptor hs_ep_in = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DIR_IN,
	.bmAttributes		= USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize		= cpu_to_le16(512),
};

static struct usb_endpoint_descriptor hs_ep_out = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DIR_OUT,
	.bmAttributes		= USB_ENDPOINT_XFER_BULK,
	.wMaxPacketSize		= cpu_to_le16(512),
};

static struct usb_interface_descriptor interface_desc = {
	.bLength		= USB_DT_INTERFACE_SIZE,
	.bDescriptorType	= USB_DT_INTERFACE,
	.bInterfaceNumber	= 0x00,
	.bAlternateSetting	= 0x00,
	.bNumEndpoints		= 0x02,
	.bInterfaceClass	= ROCKUSB_INTERFACE_CLASS,
	.bInterfaceSubClass	= ROCKUSB_INTERFACE_SUB_CLASS,
	.bInterfaceProtocol	= ROCKUSB_INTERFACE_PROTOCOL,
};

static struct usb_descriptor_header *rkusb_fs_function[] = {
	(struct usb_descriptor_header *)&interface_desc,
	(struct usb_descriptor_header *)&fs_ep_in,
	(struct usb_descriptor_header *)&fs_ep_out,
	NULL,
};

static struct usb_descriptor_header *rkusb_hs_function[] = {
	(struct usb_descriptor_header *)&interface_desc,
	(struct usb_descriptor_header *)&hs_ep_in,
	(struct usb_descriptor_header *)&hs_ep_out,
	NULL,
};

static const char rkusb_name[] = "Rockchip Rockusb";

static struct usb_string rkusb_string_defs[] = {
	[0].s = rkusb_name,
	{  }			/* end of list */
};

static struct usb_gadget_strings stringtab_rkusb = {
	.language	= 0x0409,	/* en-us */
	.strings	= rkusb_string_defs,
};

static struct usb_gadget_strings *rkusb_strings[] = {
	&stringtab_rkusb,
	NULL,
};

static struct f_rockusb *rockusb_func;
static void rx_handler_command(struct usb_ep *ep, struct usb_request *req);
static void rx_handler_dl_image(struct usb_ep *ep, struct usb_request *req);
static void rockusb_arm_command(struct f_rockusb *f_rkusb);
static void rockusb_dl_finish(struct f_rockusb *f_rkusb, u8 status);
static int rockusb_tx_write_csw(u32 tag, int residue, u8 status, int size);

struct f_rockusb *get_rkusb(void)
{
	struct f_rockusb *f_rkusb = rockusb_func;

	if (!f_rkusb) {
		f_rkusb = memalign(CONFIG_SYS_CACHELINE_SIZE, sizeof(*f_rkusb));
		if (!f_rkusb)
			return NULL;

		rockusb_func = f_rkusb;
		memset(f_rkusb, 0, sizeof(*f_rkusb));
	}

	return f_rkusb;
}

static struct usb_endpoint_descriptor *rkusb_ep_desc(
struct usb_gadget *g,
struct usb_endpoint_descriptor *fs,
struct usb_endpoint_descriptor *hs)
{
	if (gadget_is_dualspeed(g) && g->speed == USB_SPEED_HIGH)
		return hs;
	return fs;
}

static void rockusb_complete(struct usb_ep *ep, struct usb_request *req)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	int status = req->status;

	if (f_rkusb)
		f_rkusb->in_req_busy = false;

	if (!status)
		return;
	debug("status: %d ep '%s' trans: %d\n", status, ep->name, req->actual);
}

/* config the rockusb device*/
static int rockusb_bind(struct usb_configuration *c, struct usb_function *f)
{
	int id;
	struct usb_gadget *gadget = c->cdev->gadget;
	struct f_rockusb *f_rkusb = func_to_rockusb(f);
	const char *s;

	id = usb_interface_id(c, f);
	if (id < 0)
		return id;
	interface_desc.bInterfaceNumber = id;

	id = usb_string_id(c->cdev);
	if (id < 0)
		return id;

	rkusb_string_defs[0].id = id;
	interface_desc.iInterface = id;

	f_rkusb->in_ep = usb_ep_autoconfig(gadget, &fs_ep_in);
	if (!f_rkusb->in_ep)
		return -ENODEV;
	f_rkusb->in_ep->driver_data = c->cdev;

	f_rkusb->out_ep = usb_ep_autoconfig(gadget, &fs_ep_out);
	if (!f_rkusb->out_ep)
		return -ENODEV;
	f_rkusb->out_ep->driver_data = c->cdev;

	f->descriptors = rkusb_fs_function;

	if (gadget_is_dualspeed(gadget)) {
		hs_ep_in.bEndpointAddress = fs_ep_in.bEndpointAddress;
		hs_ep_out.bEndpointAddress = fs_ep_out.bEndpointAddress;
		f->hs_descriptors = rkusb_hs_function;
	}

	s = env_get("serial#");
	if (s)
		g_dnl_set_serialnumber((char *)s);

	return 0;
}

static void rockusb_unbind(struct usb_configuration *c, struct usb_function *f)
{
	/* clear the configuration*/
	memset(rockusb_func, 0, sizeof(*rockusb_func));
}

static void rockusb_disable(struct usb_function *f)
{
	struct f_rockusb *f_rkusb = func_to_rockusb(f);
	int i;

	f_rkusb->in_req_busy = false;

	usb_ep_disable(f_rkusb->out_ep);
	usb_ep_disable(f_rkusb->in_ep);

	if (f_rkusb->out_req) {
		free(f_rkusb->out_req->buf);
		usb_ep_free_request(f_rkusb->out_ep, f_rkusb->out_req);
		f_rkusb->out_req = NULL;
	}
	if (f_rkusb->in_req) {
		free(f_rkusb->in_req->buf);
		usb_ep_free_request(f_rkusb->in_ep, f_rkusb->in_req);
		f_rkusb->in_req = NULL;
	}
	for (i = 0; i < ROCKUSB_OUT_REQUESTS; i++) {
		struct rockusb_out_ctx *ctx = &f_rkusb->out_ctx[i];

		if (ctx->req) {
			free(ctx->req->buf);
			usb_ep_free_request(f_rkusb->out_ep, ctx->req);
			ctx->req = NULL;
		}
		memset(ctx, 0, sizeof(*ctx));
	}
	f_rkusb->dl_active = false;
	f_rkusb->dl_failed = false;
}

static struct usb_request *rockusb_alloc_req(struct usb_ep *ep,
					     unsigned int size)
{
	struct usb_request *req;

	req = usb_ep_alloc_request(ep, 0);
	if (!req)
		return NULL;

	req->length = size;
	req->buf = memalign(CONFIG_SYS_CACHELINE_SIZE, size);
	if (!req->buf) {
		usb_ep_free_request(ep, req);
		return NULL;
	}
	memset(req->buf, 0, size);

	return req;
}

static int rockusb_set_alt(struct usb_function *f, unsigned int interface,
			   unsigned int alt)
{
	int ret;
	int i;
	struct usb_composite_dev *cdev = f->config->cdev;
	struct usb_gadget *gadget = cdev->gadget;
	struct f_rockusb *f_rkusb = func_to_rockusb(f);
	const struct usb_endpoint_descriptor *d;

	debug("%s: func: %s intf: %d alt: %d\n",
	      __func__, f->name, interface, alt);

	d = rkusb_ep_desc(gadget, &fs_ep_out, &hs_ep_out);
	ret = usb_ep_enable(f_rkusb->out_ep, d);
	if (ret) {
		printf("failed to enable out ep\n");
		return ret;
	}

	f_rkusb->out_req = rockusb_alloc_req(f_rkusb->out_ep,
					     ROCKUSB_CMD_BUF_SIZE);
	if (!f_rkusb->out_req) {
		printf("failed to alloc out req\n");
		ret = -EINVAL;
		goto err;
	}
	f_rkusb->out_req->complete = rx_handler_command;

	for (i = 0; i < ROCKUSB_OUT_REQUESTS; i++) {
		struct rockusb_out_ctx *ctx = &f_rkusb->out_ctx[i];

		ctx->req = rockusb_alloc_req(f_rkusb->out_ep, EP_BUFFER_SIZE);
		if (!ctx->req) {
			printf("failed to alloc out data req %d\n", i);
			ret = -EINVAL;
			goto err;
		}
		ctx->req->context = ctx;
		ctx->req->complete = rx_handler_dl_image;
	}

	d = rkusb_ep_desc(gadget, &fs_ep_in, &hs_ep_in);
	ret = usb_ep_enable(f_rkusb->in_ep, d);
	if (ret) {
		printf("failed to enable in ep\n");
		goto err;
	}

	f_rkusb->in_req = rockusb_alloc_req(f_rkusb->in_ep, EP_BUFFER_SIZE);
	if (!f_rkusb->in_req) {
		printf("failed alloc req in\n");
		ret = -EINVAL;
		goto err;
	}
	f_rkusb->in_req->complete = rockusb_complete;
	f_rkusb->in_req_busy = false;

	f_rkusb->dl_active = false;
	f_rkusb->dl_failed = false;
	f_rkusb->dl_size = 0;
	f_rkusb->dl_bytes = 0;
	f_rkusb->dl_queued = 0;
	f_rkusb->dl_write_idx = 0;

	rockusb_arm_command(f_rkusb);

	return 0;
err:
	rockusb_disable(f);
	return ret;
}

static int rockusb_add(struct usb_configuration *c)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	int status;

	debug("%s: cdev: 0x%p\n", __func__, c->cdev);

	f_rkusb->usb_function.name = "f_rockusb";
	f_rkusb->usb_function.bind = rockusb_bind;
	f_rkusb->usb_function.unbind = rockusb_unbind;
	f_rkusb->usb_function.set_alt = rockusb_set_alt;
	f_rkusb->usb_function.disable = rockusb_disable;
	f_rkusb->usb_function.strings = rkusb_strings;

	status = usb_add_function(c, &f_rkusb->usb_function);
	if (status) {
		free(f_rkusb);
		rockusb_func = NULL;
	}
	return status;
}

void rockusb_dev_init(char *dev_type, int dev_index)
{
	struct f_rockusb *f_rkusb = get_rkusb();

	f_rkusb->dev_type = dev_type;
	f_rkusb->dev_index = dev_index;
}

static struct blk_desc *rockusb_get_desc(void)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	struct blk_desc *desc;

	if (f_rkusb->desc)
		return f_rkusb->desc;

	desc = blk_get_dev(f_rkusb->dev_type, f_rkusb->dev_index);
	if (!desc || desc->type == DEV_TYPE_UNKNOWN) {
		printf("invalid device \"%s\", %d\n",
		       f_rkusb->dev_type, f_rkusb->dev_index);
		return NULL;
	}

	f_rkusb->desc = desc;

	return desc;
}

DECLARE_GADGET_BIND_CALLBACK(usb_dnl_rockusb, rockusb_add);

static int rockusb_tx_write(const char *buffer, unsigned int buffer_size)
{
	struct f_rockusb *f_rkusb = rockusb_func;
	struct usb_request *in_req = f_rkusb->in_req;
	int ret;

	memcpy(in_req->buf, buffer, buffer_size);
	in_req->length = buffer_size;
	debug("Transferring 0x%x bytes\n", buffer_size);

	/*
	 * Only cancel a request that is still queued; once it has completed
	 * the gadget layer has already given it back and calling
	 * usb_ep_dequeue() on it makes controller drivers (e.g. DWC3) log a
	 * "request was not queued" error.
	 */
	if (f_rkusb->in_req_busy) {
		usb_ep_dequeue(f_rkusb->in_ep, in_req);
		f_rkusb->in_req_busy = false;
	}

	ret = usb_ep_queue(f_rkusb->in_ep, in_req, 0);
	if (ret)
		printf("Error %d on queue\n", ret);
	else
		f_rkusb->in_req_busy = true;

	return 0;
}

static int rockusb_tx_write_str(const char *buffer)
{
	return rockusb_tx_write(buffer, strlen(buffer));
}

#ifdef DEBUG
static void printcbw(char *buf)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));

	memcpy((char *)cbw, buf, USB_BULK_CB_WRAP_LEN);

	debug("cbw: signature:%x\n", cbw->signature);
	debug("cbw: tag=%x\n", cbw->tag);
	debug("cbw: data_transfer_length=%d\n", cbw->data_transfer_length);
	debug("cbw: flags=%x\n", cbw->flags);
	debug("cbw: lun=%d\n", cbw->lun);
	debug("cbw: length=%d\n", cbw->length);
	debug("cbw: ucOperCode=%x\n", cbw->CDB[0]);
	debug("cbw: ucReserved=%x\n", cbw->CDB[1]);
	debug("cbw: dwAddress:%x %x %x %x\n", cbw->CDB[5], cbw->CDB[4],
	      cbw->CDB[3], cbw->CDB[2]);
	debug("cbw: ucReserved2=%x\n", cbw->CDB[6]);
	debug("cbw: uslength:%x %x\n", cbw->CDB[8], cbw->CDB[7]);
}

static void printcsw(char *buf)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct bulk_cs_wrap, csw,
				 sizeof(struct bulk_cs_wrap));
	memcpy((char *)csw, buf, USB_BULK_CS_WRAP_LEN);
	debug("csw: signature:%x\n", csw->signature);
	debug("csw: tag:%x\n", csw->tag);
	debug("csw: residue:%x\n", csw->residue);
	debug("csw: status:%x\n", csw->status);
}
#endif

static int rockusb_tx_write_csw(u32 tag, int residue, u8 status, int size)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct bulk_cs_wrap, csw,
				 sizeof(struct bulk_cs_wrap));
	csw->signature = cpu_to_le32(USB_BULK_CS_SIG);
	csw->tag = tag;
	csw->residue = cpu_to_le32(residue);
	csw->status = status;
#ifdef DEBUG
	printcsw((char *)csw);
#endif
	return rockusb_tx_write((char *)csw, size);
}

static void tx_handler_send_csw(struct usb_ep *ep, struct usb_request *req)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	int status = req->status;

	if (f_rkusb)
		f_rkusb->in_req_busy = false;

	if (status)
		debug("status: %d ep '%s' trans: %d\n",
		      status, ep->name, req->actual);

	/* Return back to default in_req complete function after sending CSW */
	req->complete = rockusb_complete;
	rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_GOOD, USB_BULK_CS_WRAP_LEN);
}

static unsigned int rx_bytes_expected(struct usb_ep *ep, unsigned int remain)
{
	unsigned int rem;
	unsigned int maxpacket = ep->maxpacket;

	if (!remain)
		return 0;
	if (remain > EP_BUFFER_SIZE)
		return EP_BUFFER_SIZE;

	rem = remain % maxpacket;
	if (rem > 0)
		remain += maxpacket - rem;

	return remain;
}

/* usb_request complete call back to handle upload image */
static void tx_handler_ul_image(struct usb_ep *ep, struct usb_request *req)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	struct usb_request *in_req = rockusb_func->in_req;
	unsigned int transfer_size, blkcount;
	int blks, ret;

	if (f_rkusb)
		f_rkusb->in_req_busy = false;

	/* Print error status of previous transfer */
	if (req->status)
		debug("status: %d ep '%s' trans: %d len %d\n", req->status,
		      ep->name, req->actual, req->length);

	/* On transfer complete reset in_req and feedback host with CSW_GOOD */
	if (f_rkusb->ul_bytes >= f_rkusb->ul_size) {
		in_req->length = 0;
		in_req->complete = rockusb_complete;

		rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_GOOD,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}

	/* Proceed with current chunk */
	transfer_size = f_rkusb->ul_size - f_rkusb->ul_bytes;
	if (transfer_size > EP_BUFFER_SIZE)
		transfer_size = EP_BUFFER_SIZE;
	/* Read at least one block */
	blkcount = (transfer_size + f_rkusb->desc->blksz - 1) /
		   f_rkusb->desc->blksz;

	debug("ul %x bytes, %x blks, read lba %x, ul_size:%x, ul_bytes:%x, ",
	      transfer_size, blkcount, f_rkusb->lba,
	      f_rkusb->ul_size, f_rkusb->ul_bytes);

	blks = blk_dread(f_rkusb->desc, f_rkusb->lba, blkcount, in_req->buf);

	if (blks != blkcount) {
		printf("failed reading from device %s: %d\n",
		       f_rkusb->dev_type, f_rkusb->dev_index);
		in_req->length = 0;
		in_req->complete = rockusb_complete;
		rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_FAIL,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}
	f_rkusb->lba += blkcount;
	f_rkusb->ul_bytes += transfer_size;

	/* Proceed with USB request; read straight into the request buffer */
	in_req->length = transfer_size;
	in_req->complete = tx_handler_ul_image;
	debug("Uploading 0x%x bytes\n", transfer_size);
	ret = usb_ep_queue(rockusb_func->in_ep, in_req, 0);
	if (ret)
		printf("Error %d on queue\n", ret);
	else
		f_rkusb->in_req_busy = true;
}

static void rockusb_arm_command(struct f_rockusb *f_rkusb)
{
	struct usb_request *req = f_rkusb->out_req;

	if (!req)
		return;

	req->complete = rx_handler_command;
	req->length = ROCKUSB_CMD_BUF_SIZE;
	req->actual = 0;
	usb_ep_queue(f_rkusb->out_ep, req, 0);
}

static int rockusb_dl_queue_chunk(struct f_rockusb *f_rkusb,
				  struct rockusb_out_ctx *ctx)
{
	unsigned int remain = f_rkusb->dl_size - f_rkusb->dl_queued;
	unsigned int chunk, req_len;
	int ret;

	if (!remain) {
		ctx->queued = false;
		return 0;
	}

	chunk = (remain > EP_BUFFER_SIZE) ? EP_BUFFER_SIZE : remain;
	req_len = rx_bytes_expected(f_rkusb->out_ep, chunk);

	ctx->lba = f_rkusb->dl_next_lba;
	ctx->len = chunk;
	ctx->actual = 0;
	ctx->full = false;
	ctx->queued = true;

	f_rkusb->dl_next_lba += chunk / f_rkusb->desc->blksz;
	f_rkusb->dl_queued += chunk;

	ctx->req->complete = rx_handler_dl_image;
	ctx->req->length = req_len;
	ret = usb_ep_queue(f_rkusb->out_ep, ctx->req, 0);
	if (ret) {
		printf("Error %d on queue (lba %x, %x bytes)\n",
		       ret, ctx->lba, chunk);
		ctx->queued = false;
		return ret;
	}

	return 0;
}

static void rockusb_dl_finish(struct f_rockusb *f_rkusb, u8 status)
{
	int i;

	/*
	 * Clear dl_active first: a dequeue below completes requests with
	 * -ECONNRESET and their callback must not touch this transfer.
	 */
	f_rkusb->dl_active = false;
	f_rkusb->dl_failed = false;

	for (i = 0; i < ROCKUSB_OUT_REQUESTS; i++) {
		struct rockusb_out_ctx *ctx = &f_rkusb->out_ctx[i];

		if (ctx->queued) {
			ctx->queued = false;
			usb_ep_dequeue(f_rkusb->out_ep, ctx->req);
		}
		ctx->full = false;
	}

	f_rkusb->dl_size = 0;
	f_rkusb->dl_bytes = 0;
	f_rkusb->dl_queued = 0;

	rockusb_tx_write_csw(f_rkusb->tag, 0, status, USB_BULK_CS_WRAP_LEN);
}

/* usb_request complete call back to handle down load image */
static void rx_handler_dl_image(struct usb_ep *ep, struct usb_request *req)
{
	struct f_rockusb *f_rkusb = get_rkusb();
	struct rockusb_out_ctx *ctx = req->context;

	if (!f_rkusb || !ctx)
		return;

	/* Stale completion after an aborted transfer */
	if (!f_rkusb->dl_active || !ctx->queued)
		return;

	ctx->queued = false;

	if (req->status) {
		printf("Bad status: %d\n", req->status);
		ctx->actual = 0;
		f_rkusb->dl_failed = true;
	} else if (req->actual != ctx->len) {
		printf("short dl: lba %x got %u, want %u\n",
		       ctx->lba, req->actual, ctx->len);
		ctx->actual = req->actual;
		f_rkusb->dl_failed = true;
	} else {
		ctx->actual = req->actual;
	}

	ctx->full = true;
}

/*
 * Called from the rockusb command loop.  Writes one completed chunk while
 * the DWC3 gadget receives the next chunk into the other buffer.
 */
void rockusb_poll(void)
{
	struct f_rockusb *f_rkusb = rockusb_func;
	struct rockusb_out_ctx *ctx;
	unsigned int blkcnt;
	int blks;

	if (!f_rkusb || !f_rkusb->dl_active)
		return;

	ctx = &f_rkusb->out_ctx[f_rkusb->dl_write_idx];
	if (!ctx->full)
		return;

	if (f_rkusb->dl_failed || !ctx->actual ||
	    (ctx->actual % f_rkusb->desc->blksz)) {
		rockusb_dl_finish(f_rkusb, CSW_FAIL);
		rockusb_arm_command(f_rkusb);
		return;
	}

	blkcnt = ctx->actual / f_rkusb->desc->blksz;
	debug("dl %x bytes, %x blks, write lba %x, dl_size:%x, dl_bytes:%x, ",
	      ctx->actual, blkcnt, ctx->lba, f_rkusb->dl_size,
	      f_rkusb->dl_bytes);
	blks = blk_dwrite(f_rkusb->desc, ctx->lba, blkcnt, ctx->req->buf);
	if (blks != blkcnt) {
		printf("failed writing to device %s: %d\n",
		       f_rkusb->dev_type, f_rkusb->dev_index);
		rockusb_dl_finish(f_rkusb, CSW_FAIL);
		rockusb_arm_command(f_rkusb);
		return;
	}

	ctx->full = false;
	f_rkusb->dl_bytes += ctx->actual;
	f_rkusb->dl_write_idx ^= 1;

	if (f_rkusb->dl_bytes >= f_rkusb->dl_size) {
		debug("transfer 0x%x bytes done\n", f_rkusb->dl_size);
		rockusb_dl_finish(f_rkusb, CSW_GOOD);
		rockusb_arm_command(f_rkusb);
		return;
	}

	/* The buffer just written is free: give it the next chunk, if any. */
	if (f_rkusb->dl_queued < f_rkusb->dl_size) {
		if (rockusb_dl_queue_chunk(f_rkusb, ctx)) {
			rockusb_dl_finish(f_rkusb, CSW_FAIL);
			rockusb_arm_command(f_rkusb);
		}
	}
}

static void cb_test_unit_ready(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	/* Report the max block transfer hint expected by upgrade_tool */
	rockusb_tx_write_csw(cbw->tag, ROCKUSB_TUR_MAX_XFER << 24, CSW_GOOD,
			     USB_BULK_CS_WRAP_LEN);
}

static void cb_read_storage_id(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	char emmc_id[] = "EMMC ";

	printf("read storage id\n");
	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	/* Prepare for sending subsequent CSW_GOOD */
	f_rkusb->tag = cbw->tag;
	f_rkusb->in_req->complete = tx_handler_send_csw;

	rockusb_tx_write_str(emmc_id);
}

int __weak rk_get_bootrom_chip_version(unsigned int *chip_info, int size)
{
	return 0;
}

static void cb_get_chip_version(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	unsigned int chip_info[4], i;

	memset(chip_info, 0, sizeof(chip_info));
	rk_get_bootrom_chip_version(chip_info, 4);

	/*
	 * Chip Version is a string saved in BOOTROM address space Little Endian
	 *
	 * Ex for rk3288: 0x33323041 0x32303134 0x30383133 0x56323030
	 * which brings:  320A20140813V200
	 *
	 * Note that memory version do invert MSB/LSB so printing the char
	 * buffer will show: A02341023180002V
	 */
	printf("read chip version: ");
	for (i = 0; i < 4; i++) {
		printf("%c%c%c%c",
		       (chip_info[i] >> 24) & 0xFF,
		       (chip_info[i] >> 16) & 0xFF,
		       (chip_info[i] >>  8) & 0xFF,
		       (chip_info[i] >>  0) & 0xFF);
	}
	printf("\n");
	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	/* Prepare for sending subsequent CSW_GOOD */
	f_rkusb->tag = cbw->tag;
	f_rkusb->in_req->complete = tx_handler_send_csw;

	rockusb_tx_write((char *)chip_info, sizeof(chip_info));
}

static void cb_read_flash_info(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	struct blk_desc *desc;
	struct rk_flash_info finfo = {
		.block_size = ROCKCHIP_FLASH_BLOCK_SIZE,
		.ecc_bits = 0,
		.page_size = ROCKCHIP_FLASH_PAGE_SIZE,
		.access_time = 40,
		.manufacturer = 0,
		.flash_mask = 0,
	};

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	desc = rockusb_get_desc();
	if (!desc) {
		rockusb_tx_write_csw(cbw->tag, 0, CSW_FAIL,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}

	finfo.flash_size = (u32)desc->lba;
	if (finfo.flash_size)
		finfo.flash_mask = 1;

	debug("read flash info: size=0x%x block_size=%u page_size=%u\n",
	      finfo.flash_size, finfo.block_size, finfo.page_size);

	f_rkusb->tag = cbw->tag;
	f_rkusb->in_req->complete = tx_handler_send_csw;
	rockusb_tx_write((char *)&finfo, sizeof(finfo));
}

static void cb_get_storage_media(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	struct blk_desc *desc;
	u32 media = ROCKUSB_MEDIA_UNKNOWN;
	u32 len;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	desc = rockusb_get_desc();
	if (!desc) {
		rockusb_tx_write_csw(cbw->tag, 0, CSW_FAIL,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}

	switch (desc->uclass_id) {
	case UCLASS_MMC:
		media = desc->removable ? ROCKUSB_MEDIA_SD0 :
					  ROCKUSB_MEDIA_EMMC;
		break;
	case UCLASS_MTD:
		media = ROCKUSB_MEDIA_SPI_NOR;
		break;
	case UCLASS_SCSI:
		media = ROCKUSB_MEDIA_SATA;
		break;
	case UCLASS_NVME:
		media = ROCKUSB_MEDIA_PCIE;
		break;
	default:
		break;
	}

	len = le32_to_cpu(cbw->data_transfer_length);
	if (len > sizeof(media))
		len = sizeof(media);

	f_rkusb->tag = cbw->tag;
	if (len) {
		f_rkusb->in_req->complete = tx_handler_send_csw;
		rockusb_tx_write((char *)&media, len);
	} else {
		rockusb_tx_write_csw(cbw->tag, 0, CSW_GOOD,
				     USB_BULK_CS_WRAP_LEN);
	}
}

static void cb_read_capacity(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	struct blk_desc *desc;
	u8 cap[64] = {0};
	u32 len;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);

	desc = rockusb_get_desc();
	if (!desc) {
		rockusb_tx_write_csw(cbw->tag, 0, CSW_FAIL,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}

	/*
	 * Capability bits used by Rockchip tools:
	 *   bit 0: Direct LBA (LBA_READ/WRITE commands)
	 *   bit 2: First 4M access
	 *   bit 4: New vendor storage API
	 *   buf[1] bit 1: switch storage
	 *   buf[1] bit 2: LBA write parity
	 */
	if (desc->uclass_id == UCLASS_MMC || desc->uclass_id == UCLASS_NVME)
		cap[0] = 0x01 | 0x04 | 0x10;
	else
		cap[0] = 0x01 | 0x10;
	cap[1] = 0x02 | 0x04;

	len = le32_to_cpu(cbw->data_transfer_length);
	if (len > sizeof(cap))
		len = sizeof(cap);

	f_rkusb->tag = cbw->tag;
	if (len) {
		f_rkusb->in_req->complete = tx_handler_send_csw;
		rockusb_tx_write((char *)cap, len);
	} else {
		rockusb_tx_write_csw(cbw->tag, 0, CSW_GOOD,
				     USB_BULK_CS_WRAP_LEN);
	}
}

static void cb_read_lba(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	int sector_count;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
	sector_count = (int)get_unaligned_be16(&cbw->CDB[7]);
	f_rkusb->tag = cbw->tag;

	if (!f_rkusb->desc) {
		char *type = f_rkusb->dev_type;
		int index = f_rkusb->dev_index;

		f_rkusb->desc = blk_get_dev(type, index);
		if (!f_rkusb->desc ||
		    f_rkusb->desc->type == DEV_TYPE_UNKNOWN) {
			printf("invalid device \"%s\", %d\n", type, index);
			rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_FAIL,
					     USB_BULK_CS_WRAP_LEN);
			return;
		}
	}

	f_rkusb->lba = get_unaligned_be32(&cbw->CDB[2]);
	f_rkusb->ul_size = sector_count * f_rkusb->desc->blksz;
	f_rkusb->ul_bytes = 0;

	debug("require read %x bytes, %x sectors from lba %x\n",
	      f_rkusb->ul_size, sector_count, f_rkusb->lba);

	if (f_rkusb->ul_size == 0)  {
		rockusb_tx_write_csw(cbw->tag, cbw->data_transfer_length,
				     CSW_FAIL, USB_BULK_CS_WRAP_LEN);
		return;
	}

	/* Start right now sending first chunk */
	tx_handler_ul_image(ep, req);
}

static void cb_write_lba(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	int sector_count;
	int i;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
	sector_count = (int)get_unaligned_be16(&cbw->CDB[7]);
	f_rkusb->tag = cbw->tag;

	if (!f_rkusb->desc) {
		char *type = f_rkusb->dev_type;
		int index = f_rkusb->dev_index;

		f_rkusb->desc = blk_get_dev(type, index);
		if (!f_rkusb->desc ||
		    f_rkusb->desc->type == DEV_TYPE_UNKNOWN) {
			printf("invalid device \"%s\", %d\n", type, index);
			rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_FAIL,
					     USB_BULK_CS_WRAP_LEN);
			return;
		}
	}

	f_rkusb->dl_size = sector_count * f_rkusb->desc->blksz;
	f_rkusb->dl_bytes = 0;
	f_rkusb->dl_queued = 0;
	f_rkusb->dl_next_lba = get_unaligned_be32(&cbw->CDB[2]);
	f_rkusb->dl_write_idx = 0;
	f_rkusb->dl_failed = false;

	debug("require write %x bytes, %x sectors to lba %x\n",
	      f_rkusb->dl_size, sector_count, f_rkusb->dl_next_lba);

	if (f_rkusb->dl_size == 0) {
		rockusb_tx_write_csw(cbw->tag, cbw->data_transfer_length,
				     CSW_FAIL, USB_BULK_CS_WRAP_LEN);
		return;
	}

	for (i = 0; i < ROCKUSB_OUT_REQUESTS; i++) {
		f_rkusb->out_ctx[i].full = false;
		f_rkusb->out_ctx[i].queued = false;
	}

	f_rkusb->dl_active = true;

	/*
	 * Keep two chunks in flight: the first chunk's completion callback
	 * returns immediately and the next chunk is received by the DWC3
	 * hardware while rockusb_poll() writes the previous one to storage.
	 */
	for (i = 0; i < ROCKUSB_OUT_REQUESTS; i++) {
		if (f_rkusb->dl_queued >= f_rkusb->dl_size)
			break;
		if (rockusb_dl_queue_chunk(f_rkusb, &f_rkusb->out_ctx[i])) {
			rockusb_dl_finish(f_rkusb, CSW_FAIL);
			return;
		}
	}
}

static void cb_erase_lba(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();
	int sector_count, lba, blks;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
	sector_count = (int)get_unaligned_be16(&cbw->CDB[7]);
	f_rkusb->tag = cbw->tag;

	if (!f_rkusb->desc) {
		char *type = f_rkusb->dev_type;
		int index = f_rkusb->dev_index;

		f_rkusb->desc = blk_get_dev(type, index);
		if (!f_rkusb->desc ||
		    f_rkusb->desc->type == DEV_TYPE_UNKNOWN) {
			printf("invalid device \"%s\", %d\n", type, index);
			rockusb_tx_write_csw(f_rkusb->tag, 0, CSW_FAIL,
					     USB_BULK_CS_WRAP_LEN);
			return;
		}
	}

	lba = get_unaligned_be32(&cbw->CDB[2]);

	debug("require erase %x sectors from lba %x\n",
	      sector_count, lba);

	blks = blk_derase(f_rkusb->desc, lba, sector_count);
	if (blks != sector_count) {
		printf("failed erasing device %s: %d\n", f_rkusb->dev_type,
		       f_rkusb->dev_index);
		rockusb_tx_write_csw(f_rkusb->tag,
				     cbw->data_transfer_length, CSW_FAIL,
				     USB_BULK_CS_WRAP_LEN);
		return;
	}

	rockusb_tx_write_csw(cbw->tag, cbw->data_transfer_length, CSW_GOOD,
			     USB_BULK_CS_WRAP_LEN);
}

void __weak rkusb_set_reboot_flag(int flag)
{
	struct f_rockusb *f_rkusb = get_rkusb();

	printf("rockkusb set reboot flag: %d\n", f_rkusb->reboot_flag);
}

static void compl_do_reset(struct usb_ep *ep, struct usb_request *req)
{
	struct f_rockusb *f_rkusb = get_rkusb();

	if (f_rkusb)
		f_rkusb->in_req_busy = false;

	rkusb_set_reboot_flag(f_rkusb->reboot_flag);
	do_reset(NULL, 0, 0, NULL);
}

static void cb_reboot(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	struct f_rockusb *f_rkusb = get_rkusb();

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
	f_rkusb->reboot_flag = cbw->CDB[1];
	rockusb_func->in_req->complete = compl_do_reset;
	rockusb_tx_write_csw(cbw->tag, cbw->data_transfer_length, CSW_GOOD,
			     USB_BULK_CS_WRAP_LEN);
}

static void cb_not_support(struct usb_ep *ep, struct usb_request *req)
{
	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
	printf("Rockusb command %x not support yet\n", cbw->CDB[0]);
	rockusb_tx_write_csw(cbw->tag, 0, CSW_FAIL, USB_BULK_CS_WRAP_LEN);
}

static const struct cmd_dispatch_info cmd_dispatch_info[] = {
	{
		.cmd = K_FW_TEST_UNIT_READY,
		.cb = cb_test_unit_ready,
	},
	{
		.cmd = K_FW_READ_FLASH_ID,
		.cb = cb_read_storage_id,
	},
	{
		.cmd = K_FW_SET_DEVICE_ID,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_TEST_BAD_BLOCK,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_READ_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_WRITE_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_ERASE_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_WRITE_SPARE,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_READ_SPARE,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_ERASE_10_FORCE,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_GET_VERSION,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_LBA_READ_10,
		.cb = cb_read_lba,
	},
	{
		.cmd = K_FW_LBA_WRITE_10,
		.cb = cb_write_lba,
	},
	{
		.cmd = K_FW_ERASE_SYS_DISK,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SDRAM_READ_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SDRAM_WRITE_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SDRAM_EXECUTE,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_READ_FLASH_INFO,
		.cb = cb_read_flash_info,
	},
	{
		.cmd = K_FW_GET_CHIP_VER,
		.cb = cb_get_chip_version,
	},
	{
		.cmd = K_FW_LOW_FORMAT,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SET_RESET_FLAG,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SPI_READ_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_SPI_WRITE_10,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_LBA_ERASE_10,
		.cb = cb_erase_lba,
	},
	{
		.cmd = K_FW_GET_STORAGE_MEDIA,
		.cb = cb_get_storage_media,
	},
	{
		.cmd = K_FW_READ_CAPACITY,
		.cb = cb_read_capacity,
	},
	{
		.cmd = K_FW_SESSION,
		.cb = cb_not_support,
	},
	{
		.cmd = K_FW_RESET,
		.cb = cb_reboot,
	},
};

static void rx_handler_command(struct usb_ep *ep, struct usb_request *req)
{
	void (*func_cb)(struct usb_ep *ep, struct usb_request *req) = NULL;
	struct f_rockusb *f_rkusb = get_rkusb();

	ALLOC_CACHE_ALIGN_BUFFER(struct fsg_bulk_cb_wrap, cbw,
				 sizeof(struct fsg_bulk_cb_wrap));
	char *cmdbuf = req->buf;
	int i;

	if (req->status || req->length == 0)
		return;

	memcpy((char *)cbw, req->buf, USB_BULK_CB_WRAP_LEN);
#ifdef DEBUG
	printcbw(req->buf);
#endif

	for (i = 0; i < ARRAY_SIZE(cmd_dispatch_info); i++) {
		if (cmd_dispatch_info[i].cmd == cbw->CDB[0]) {
			func_cb = cmd_dispatch_info[i].cb;
			break;
		}
	}

	if (!func_cb) {
		printf("unknown command: %s\n", (char *)req->buf);
		rockusb_tx_write_str("FAILunknown command");
	} else {
		if (req->actual < req->length) {
			u8 *buf = (u8 *)req->buf;

			buf[req->actual] = 0;
			func_cb(ep, req);
		} else {
			puts("buffer overflow\n");
			rockusb_tx_write_str("FAILbuffer overflow");
		}
	}

	*cmdbuf = '\0';
	req->actual = 0;

	/* A write data phase owns the OUT endpoint until it finishes; the
	 * command request is re-armed from rockusb_poll() then. */
	if (f_rkusb->dl_active)
		return;

	rockusb_arm_command(f_rkusb);
}
