// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c) 2015 Google, Inc
 */

#include <bmp_layout.h>
#include <dm.h>
#include <log.h>
#include <mapmem.h>
#include <splash.h>
#include <string.h>
#include <video.h>
#include <watchdog.h>
#include <asm/unaligned.h>

#define BMP_RLE8_ESCAPE		0
#define BMP_RLE8_EOL		0
#define BMP_RLE8_EOBMP		1
#define BMP_RLE8_DELTA		2

/**
 * get_bmp_col_16bpp() - Convert a colour-table entry into a 16bpp pixel value
 *
 * Return: value to write to the 16bpp frame buffer for this palette entry
 */
static uint get_bmp_col_16bpp(struct bmp_color_table_entry cte)
{
	return ((cte.red   << 8) & 0xf800) |
		((cte.green << 3) & 0x07e0) |
		((cte.blue  >> 3) & 0x001f);
}

/**
 * get_bmp_col_x2r10g10b10() - Convert a colour-table entry into a x2r10g10b10  pixel value
 *
 * Return: value to write to the x2r10g10b10 frame buffer for this palette entry
 */
static u32 get_bmp_col_x2r10g10b10(struct bmp_color_table_entry *cte)
{
	return ((cte->red << 22U) |
		(cte->green << 12U) |
		(cte->blue << 2U));
}

/**
 * get_bmp_col_rgba8888() - Convert a colour-table entry into a rgba8888 pixel value
 *
 * Return: value to write to the rgba8888 frame buffer for this palette entry
 */
static u32 get_bmp_col_rgba8888(struct bmp_color_table_entry *cte)
{
	return ((cte->red) |
		(cte->green << 8) |
		(cte->blue << 16) | 0xff << 24U);
}

/**
 * put_pixel() - Write a pixel to the frame buffer
 *
 * The value is stored little endian, in as many bytes as the frame buffer
 * uses per pixel.
 *
 * @fb: Place in frame buffer to update
 * @bpix: Frame buffer bits-per-pixel
 * @val: Value of the pixel
 */
static void put_pixel(u8 *fb, uint bpix, u32 val)
{
	*fb++ = val;
	if (bpix > 8) {
		*fb++ = val >> 8;
		if (bpix > 16) {
			*fb++ = val >> 16;
			*fb++ = val >> 24;
		}
	}
}

/**
 * palette_pix() - Colour of a palette entry for the frame buffer
 * @cte: Palette entry of the bitmap
 * @bpix: Frame buffer bits-per-pixel
 * @eformat: Frame buffer pixel format
 * Return: value for put_pixel()
 */
static u32 palette_pix(struct bmp_color_table_entry *cte, uint bpix,
		       enum video_format eformat)
{
	if (bpix == 16)
		return get_bmp_col_16bpp(*cte);
	if (eformat == VIDEO_X2R10G10B10)
		return get_bmp_col_x2r10g10b10(cte);
	if (eformat == VIDEO_RGBA8888)
		return get_bmp_col_rgba8888(cte);

	/* the frame buffer takes the entry byte by byte, then a zero */
	return cte->blue | cte->green << 8 | cte->red << 16;
}

/**
 * bmp24_pix() - Value of a pixel of a 24bpp bitmap for the frame buffer
 * @pix: The pixel, blue, green and red
 * @bpix: Frame buffer bits-per-pixel
 * @eformat: Frame buffer pixel format
 * Return: value for put_pixel()
 */
static u32 bmp24_pix(const uchar *pix, uint bpix, enum video_format eformat)
{
	if (bpix == 16)
		return ((pix[2] >> 3) << 11) | ((pix[1] >> 2) << 5) |
			(pix[0] >> 3);
	if (eformat == VIDEO_X2R10G10B10)
		return pix[0] << 2U | pix[1] << 12U | pix[2] << 22U;
	if (eformat == VIDEO_RGBA8888)
		return pix[2] | pix[1] << 8 | pix[0] << 16 | 0xffU << 24;

	return pix[0] | pix[1] << 8 | pix[2] << 16;
}

/**
 * bmp32_pix() - Value of a pixel of a 32bpp bitmap for the frame buffer
 * @pix: The pixel, blue, green, red and alpha
 * @eformat: Frame buffer pixel format
 * Return: value for put_pixel()
 */
static u32 bmp32_pix(const uchar *pix, enum video_format eformat)
{
	if (eformat == VIDEO_X2R10G10B10)
		return pix[0] << 2U | pix[1] << 12U | pix[2] << 22U |
			(pix[3] >> 6) << 30U;
	if (eformat == VIDEO_RGBA8888)
		return pix[2] | pix[1] << 8 | pix[0] << 16 | 0xffU << 24;

	return pix[0] | pix[1] << 8 | pix[2] << 16 | pix[3] << 24;
}

/**
 * bmp_pix() - Value of a pixel of a bitmap for the frame buffer
 * @pix: The pixel in the bitmap
 * @bmp_bpix: Bits per pixel of the bitmap
 * @bpix: Frame buffer bits-per-pixel
 * @eformat: Frame buffer pixel format
 * @palette: Colour table of the bitmap, for 8bpp bitmaps
 * Return: value for put_pixel(); an 8bpp frame buffer takes the palette
 * index of an 8bpp bitmap
 */
static u32 bmp_pix(const uchar *pix, uint bmp_bpix, uint bpix,
		   enum video_format eformat,
		   struct bmp_color_table_entry *palette)
{
	switch (bmp_bpix) {
	case 24:
		return bmp24_pix(pix, bpix, eformat);
	case 32:
		return bmp32_pix(pix, eformat);
	}
	if (bpix == 8)
		return *pix;

	return palette_pix(&palette[*pix], bpix, eformat);
}

/**
 * write_pix8() - Write a pixel from a BMP image into the framebuffer
 *
 * This handles frame buffers with 8, 16 or 32 bits per pixel
 *
 * @fb: Place in frame buffer to update
 * @bpix: Frame buffer bits-per-pixel, which controls how many bytes are written
 * @eformat: Frame buffer pixel format
 * @palette: BMP palette table
 * @bmap: Pointer to BMP bitmap position to write. This contains a single byte
 *	which is either written directly (bpix == 8) or used to look up the
 *	palette to get a colour to write
 */
static void write_pix8(u8 *fb, uint bpix, enum video_format eformat,
		       struct bmp_color_table_entry *palette, u8 *bmap)
{
	put_pixel(fb, bpix, bmp_pix(bmap, 8, bpix, eformat, palette));
}

static void draw_unencoded_bitmap(u8 **fbp, uint bpix,
				  enum video_format eformat, uchar *bmap,
				  struct bmp_color_table_entry *palette,
				  int cnt)
{
	u8 *fb = *fbp;

	while (cnt > 0) {
		write_pix8(fb, bpix, eformat, palette, bmap++);
		fb += bpix / 8;
		cnt--;
	}
	*fbp = fb;
}

static void draw_encoded_bitmap(u8 **fbp, uint bpix, enum video_format eformat,
				struct bmp_color_table_entry *palette, u8 *bmap,
				int cnt)
{
	u8 *fb = *fbp;

	while (cnt > 0) {
		write_pix8(fb, bpix, eformat, palette, bmap);
		fb += bpix / 8;
		cnt--;
	}
	*fbp = fb;
}

static void video_display_rle8_bitmap(struct udevice *dev,
				      struct bmp_image *bmp, uint bpix,
				      struct bmp_color_table_entry *palette,
				      uchar *fb, int x_off, int y_off,
				      ulong width, ulong height)
{
	struct video_priv *priv = dev_get_uclass_priv(dev);
	uchar *bmap;
	ulong cnt, runlen;
	int x, y;
	int decode = 1;
	uint bytes_per_pixel = bpix / 8;
	enum video_format eformat = priv->format;

	debug("%s\n", __func__);
	bmap = (uchar *)bmp + get_unaligned_le32(&bmp->header.data_offset);

	x = 0;
	y = height - 1;

	while (decode) {
		if (bmap[0] == BMP_RLE8_ESCAPE) {
			switch (bmap[1]) {
			case BMP_RLE8_EOL:
				/* end of line */
				bmap += 2;
				x = 0;
				y--;
				fb -= width * bytes_per_pixel +
					priv->line_length;
				break;
			case BMP_RLE8_EOBMP:
				/* end of bitmap */
				decode = 0;
				break;
			case BMP_RLE8_DELTA:
				/* delta run */
				x += bmap[2];
				y -= bmap[3];
				fb = (uchar *)(priv->fb +
					(y + y_off - 1) * priv->line_length +
					(x + x_off) * bytes_per_pixel);
				bmap += 4;
				break;
			default:
				/* unencoded run */
				runlen = bmap[1];
				bmap += 2;
				if (y < height) {
					if (x < width) {
						if (x + runlen > width)
							cnt = width - x;
						else
							cnt = runlen;
						draw_unencoded_bitmap(
							&fb, bpix, eformat,
							bmap, palette, cnt);
					}
					x += runlen;
				}
				bmap += runlen;
				if (runlen & 1)
					bmap++;
			}
		} else {
			/* encoded run */
			if (y < height) {
				runlen = bmap[0];
				if (x < width) {
					/* aggregate the same code */
					while (bmap[0] == 0xff &&
					       bmap[2] != BMP_RLE8_ESCAPE &&
					       bmap[1] == bmap[3]) {
						runlen += bmap[2];
						bmap += 2;
					}
					if (x + runlen > width)
						cnt = width - x;
					else
						cnt = runlen;
					draw_encoded_bitmap(&fb, bpix, eformat,
							    palette, &bmap[1],
							    cnt);
				}
				x += runlen;
			}
			bmap += 2;
		}
	}
}

/**
 * video_splash_align_axis() - Align a single coordinate
 *
 *- if a coordinate is 0x7fff then the image will be centred in
 *  that direction
 *- if a coordinate is -ve then it will be offset to the
 *  left/top of the centre by that many pixels
 *- if a coordinate is positive it will be used unchnaged.
 *
 * @axis:	Input and output coordinate
 * @panel_size:	Size of panel in pixels for that axis
 * @picture_size:	Size of bitmap in pixels for that axis
 */
static void video_splash_align_axis(int *axis, unsigned long panel_size,
				    unsigned long picture_size)
{
	long panel_picture_delta = panel_size - picture_size;
	long axis_alignment;

	if (*axis == BMP_ALIGN_CENTER)
		axis_alignment = panel_picture_delta / 2;
	else if (*axis < 0)
		axis_alignment = panel_picture_delta + *axis + 1;
	else
		return;

	*axis = max(0, (int)axis_alignment);
}

void video_bmp_get_info(void *bmp_image, ulong *widthp, ulong *heightp,
			uint *bpixp)
{
	struct bmp_image *bmp = bmp_image;

	*widthp = get_unaligned_le32(&bmp->header.width);
	*heightp = get_unaligned_le32(&bmp->header.height);
	*bpixp = get_unaligned_le16(&bmp->header.bit_count);
}

/**
 * struct bmp_rle8 - decoder of an RLE8 compressed bitmap
 * @bmap: next byte of the stream
 * @width: width of the image in pixels
 * @x: column the next pixel goes to, width after the last one of a line
 * @gap: number of pixels to come that the stream leaves to the frame buffer
 * @run: number of pixels left in @buf
 * @done: the stream has ended, the rest of the image stays as it is
 * @buf: palette indices of the run being decoded
 */
struct bmp_rle8 {
	const uchar *bmap;
	ulong width;
	ulong x;
	ulong gap;
	ushort run;
	bool done;
	u8 buf[256];
};

/**
 * bmp_rle8_index() - Decode the next pixel of an RLE8 compressed bitmap
 * @rle: Decoder
 *
 * The pixels come in the order the image is stored in, from the bottom line
 * up. An end of line or a delta escape leaves pixels of the image alone;
 * they are the gaps of the stream.
 *
 * Return: palette index, -1 for a gap
 */
static int bmp_rle8_index(struct bmp_rle8 *rle)
{
	ulong run;

	for (;;) {
		if (rle->run) {
			rle->x++;
			return rle->buf[--rle->run];
		}
		if (rle->gap) {
			rle->gap--;
			return -1;
		}
		if (rle->done)
			return -1;

		if (rle->bmap[0]) {
			/* encoded run: one index for many pixels */
			run = rle->bmap[0];
			memset(rle->buf, rle->bmap[1], run);
			rle->run = run;
			rle->bmap += 2;
		} else if (rle->bmap[1] == BMP_RLE8_EOL) {
			/* the rest of the line stays as it is */
			rle->gap = rle->width - rle->x;
			rle->x = 0;
			rle->bmap += 2;
		} else if (rle->bmap[1] == BMP_RLE8_EOBMP) {
			rle->done = true;
		} else if (rle->bmap[1] == BMP_RLE8_DELTA) {
			/* pixels to the right and lines above stay as they are */
			rle->gap = (ulong)rle->bmap[3] * rle->width + rle->bmap[2];
			rle->x += rle->bmap[2];
			rle->bmap += 4;
		} else {
			/* unencoded run: the indices follow, padded to a word */
			run = rle->bmap[1];
			memcpy(rle->buf, rle->bmap + 2, run);
			rle->run = run;
			rle->bmap += 2 + run + (run & 1);
		}
	}
}

/**
 * bmp_rotated_pos() - Place of a pixel of the rotated view in the frame buffer
 * @priv: Video device
 * @rot: Rotation of the display, see struct video_priv
 * @x, @y: Position of the pixel in the view of the user
 * @colp, @rowp: Column and row of the pixel in the frame buffer
 */
static void bmp_rotated_pos(const struct video_priv *priv, int rot, int x,
			    int y, int *colp, int *rowp)
{
	switch (rot) {
	case 1:
		/* 90 degrees: the top of the view is the right edge of the panel */
		*colp = priv->xsize - 1 - y;
		*rowp = x;
		break;
	case 2:
		*colp = priv->xsize - 1 - x;
		*rowp = priv->ysize - 1 - y;
		break;
	default:
		/* 270 degrees: the top of the view is the left edge of the panel */
		*colp = y;
		*rowp = priv->ysize - 1 - x;
	}
}

/**
 * video_bmp_display_rotated() - Draw a bitmap on a rotated display
 *
 * The image stands upright in the view of the user: every pixel goes where
 * the rotation maps its position to. What reaches beyond the edge of the
 * panel is cut off.
 *
 * @dev: Video device
 * @rot: Rotation of the display, see struct video_priv
 * @bmp: Bitmap to display
 * @x, @y: Position of the image in the view of the user
 * Return: 0 if OK, -ve on error
 */
static int video_bmp_display_rotated(struct udevice *dev, int rot,
				     struct bmp_image *bmp, int x, int y)
{
	struct video_priv *priv = dev_get_uclass_priv(dev);
	enum video_format eformat = priv->format;
	struct bmp_color_table_entry *palette;
	uint bpix = VNBITS(priv->bpix);
	uint pbytes = VNBYTES(priv->bpix);
	ulong width, height, padded_width, row_bytes;
	uint bmp_bpix;
	long col_step;
	int xsize = priv->xsize, ysize = priv->ysize;
	const uchar *bmap;
	int x0, y0, x1, y1;
	int i, j, col0, col1, row0, row1;
	struct bmp_rle8 rle = {};

	video_bmp_get_info(bmp, &width, &height, &bmp_bpix);
	palette = (void *)bmp + 14 + get_unaligned_le16(&bmp->header.size);
	if (bmp_bpix == 16 && !CONFIG_IS_ENABLED(BMP_16BPP))
		return 0;
	if (bmp_bpix == 24 && !CONFIG_IS_ENABLED(BMP_24BPP))
		return 0;
	if (bmp_bpix == 32 && !CONFIG_IS_ENABLED(BMP_32BPP))
		return 0;

	/* the view of the user has the turned size of the panel */
	if (rot % 2) {
		xsize = priv->ysize;
		ysize = priv->xsize;
	}

	/* the part of the image that fits into the view */
	x0 = max(0, -x);
	y0 = max(0, -y);
	x1 = min_t(long, width, (long)xsize - x);
	y1 = min_t(long, height, (long)ysize - y);
	if (x1 <= x0 || y1 <= y0)
		return 0;

	/*
	 * Frame buffer step from one pixel of an image line to the next; the
	 * lines are stored from the bottom up.
	 */
	switch (rot) {
	case 1:
		col_step = priv->line_length;	/* image lines run down the panel */
		break;
	case 2:
		col_step = -(long)pbytes;
		break;
	default:
		col_step = -(long)priv->line_length;	/* image lines run up the panel */
	}

	bmap = (uchar *)bmp + get_unaligned_le32(&bmp->header.data_offset);

	if (bmp_bpix == 8 && CONFIG_IS_ENABLED(VIDEO_BMP_RLE8) &&
	    get_unaligned_le32(&bmp->header.compression) == BMP_BI_RLE8) {
		/* the stream cannot skip pixels: decode all, draw the visible ones */
		rle.bmap = bmap;
		rle.width = width;
		for (i = 0; i < height; i++) {
			int by = height - 1 - i;
			bool visible = by >= y0 && by < y1;
			u8 *fb = NULL;
			int col, row;

			schedule();
			for (j = 0; j < width; j++) {
				int index = bmp_rle8_index(&rle);

				if (!visible)
					continue;
				if (j == x0) {
					bmp_rotated_pos(priv, rot, x + j, y + by,
							&col, &row);
					fb = (u8 *)priv->fb +
					     row * priv->line_length + col * pbytes;
				} else if (j == x1) {
					fb = NULL;
				}
				if (!fb)
					continue;
				if (index >= 0)
					put_pixel(fb, bpix, bpix == 8 ? index :
						  palette_pix(&palette[index],
							      bpix, eformat));
				fb += col_step;
			}
		}
	} else {
		padded_width = (width & 0x3 ? (width & ~0x3) + 4 : width);
		row_bytes = bmp_bpix == 32 ? width * 4 : padded_width * (bmp_bpix / 8);

		for (i = 0; i < height; i++) {
			int by = height - 1 - i;
			const uchar *pix;
			u8 *fb;
			int col, row;

			if (by < y0 || by >= y1)
				continue;
			pix = bmap + i * row_bytes + x0 * (bmp_bpix / 8);
			bmp_rotated_pos(priv, rot, x + x0, y + by, &col, &row);
			fb = (u8 *)priv->fb + row * priv->line_length + col * pbytes;
			for (j = x0; j < x1; j++) {
				put_pixel(fb, bpix,
					  bmp_pix(pix, bmp_bpix, bpix, eformat, palette));
				pix += bmp_bpix / 8;
				fb += col_step;
			}
			schedule();
		}
	}

	/* the updated rectangle is the visible part of the image, turned */
	bmp_rotated_pos(priv, rot, x + x0, y + y0, &col0, &row0);
	bmp_rotated_pos(priv, rot, x + x1 - 1, y + y1 - 1, &col1, &row1);
	video_damage(dev, min(col0, col1), min(row0, row1),
		     abs(col1 - col0) + 1, abs(row1 - row0) + 1);

	return video_sync(dev, false);
}

int video_bmp_display(struct udevice *dev, ulong bmp_image, int x, int y,
		      bool align)
{
	struct video_priv *priv = dev_get_uclass_priv(dev);
	int i, j;
	uchar *start, *fb;
	struct bmp_image *bmp = map_sysmem(bmp_image, 0);
	uchar *bmap;
	ushort padded_width;
	unsigned long width, height, byte_width;
	unsigned long pwidth = priv->xsize, pheight = priv->ysize;
	unsigned colours, bpix, bmp_bpix;
	enum video_format eformat;
	struct bmp_color_table_entry *palette;
	int hdr_size;

	if (!bmp || !(bmp->header.signature[0] == 'B' &&
	    bmp->header.signature[1] == 'M')) {
		printf("Error: no valid bmp image at %lx\n", bmp_image);

		return -EINVAL;
	}

	video_bmp_get_info(bmp, &width, &height, &bmp_bpix);
	hdr_size = get_unaligned_le16(&bmp->header.size);
	debug("hdr_size=%d, bmp_bpix=%d\n", hdr_size, bmp_bpix);
	palette = (void *)bmp + 14 + hdr_size;

	colours = 1 << bmp_bpix;

	bpix = VNBITS(priv->bpix);
	eformat = priv->format;

	if (bpix != 1 && bpix != 8 && bpix != 16 && bpix != 32) {
		printf("Error: %d bit/pixel mode, but BMP has %d bit/pixel\n",
		       bpix, bmp_bpix);

		return -EINVAL;
	}

	/*
	 * We support displaying 8bpp and 24bpp BMPs on 16bpp LCDs
	 * and displaying 24bpp BMPs on 32bpp LCDs
	 */
	if (bpix != bmp_bpix &&
	    !(bmp_bpix == 8 && bpix == 16) &&
	    !(bmp_bpix == 8 && bpix == 24) &&
	    !(bmp_bpix == 8 && bpix == 32) &&
	    !(bmp_bpix == 24 && bpix == 16) &&
	    !(bmp_bpix == 24 && bpix == 32)) {
		printf("Error: %d bit/pixel mode, but BMP has %d bit/pixel\n",
		       bpix, colours);
		return -EPERM;
	}

	debug("Display-bmp: %d x %d  with %d colours, display %d\n",
	      (int)width, (int)height, (int)colours, 1 << bpix);

	padded_width = (width & 0x3 ? (width & ~0x3) + 4 : width);

	/* a rotated display shows its content in a view of the turned size */
	if (priv->rot % 2) {
		pwidth = priv->ysize;
		pheight = priv->xsize;
	}

	if (align) {
		video_splash_align_axis(&x, pwidth, width);
		video_splash_align_axis(&y, pheight, height);
	}

	if (priv->rot)
		return video_bmp_display_rotated(dev, priv->rot, bmp, x, y);

	if ((x + width) > pwidth)
		width = pwidth - x;
	if ((y + height) > priv->ysize)
		height = priv->ysize - y;

	bmap = (uchar *)bmp + get_unaligned_le32(&bmp->header.data_offset);
	start = (uchar *)(priv->fb +
		(y + height) * priv->line_length + x * bpix / 8);

	/* Move back to the final line to be drawn */
	fb = start - priv->line_length;

	switch (bmp_bpix) {
	case 1:
	case 8:
		if (CONFIG_IS_ENABLED(VIDEO_BMP_RLE8)) {
			u32 compression = get_unaligned_le32(
				&bmp->header.compression);
			debug("compressed %d %d\n", compression, BMP_BI_RLE8);
			if (compression == BMP_BI_RLE8) {
				video_display_rle8_bitmap(dev, bmp, bpix, palette, fb,
							  x, y, width, height);
				break;
			}
		}

		/* Not compressed */
		byte_width = width * (bpix / 8);
		if (!byte_width)
			byte_width = width;

		for (i = 0; i < height; ++i) {
			schedule();
			for (j = 0; j < width; j++) {
				write_pix8(fb, bpix, eformat, palette, bmap);
				bmap++;
				fb += bpix / 8;
			}
			bmap += (padded_width - width);
			fb -= byte_width + priv->line_length;
		}
		break;
	case 16:
		if (CONFIG_IS_ENABLED(BMP_16BPP)) {
			for (i = 0; i < height; ++i) {
				schedule();
				for (j = 0; j < width; j++) {
					*fb++ = *bmap++;
					*fb++ = *bmap++;
				}
				bmap += (padded_width - width);
				fb -= width * 2 + priv->line_length;
			}
		}
		break;
	case 24:
		if (CONFIG_IS_ENABLED(BMP_24BPP)) {
			for (i = 0; i < height; ++i) {
				for (j = 0; j < width; j++) {
					put_pixel(fb, bpix, bmp24_pix(bmap, bpix, eformat));
					bmap += 3;
					fb += bpix / 8;
				}
				fb -= priv->line_length + width * (bpix / 8);
				bmap += (padded_width - width);
			}
		}
		break;
	case 32:
		if (CONFIG_IS_ENABLED(BMP_32BPP)) {
			for (i = 0; i < height; ++i) {
				for (j = 0; j < width; j++) {
					put_pixel(fb, bpix, bmp32_pix(bmap, eformat));
					bmap += 4;
					fb += bpix / 8;
				}
				fb -= priv->line_length + width * (bpix / 8);
			}
		}
		break;
	default:
		break;
	};

	video_damage(dev, x, y, width, height);

	return video_sync(dev, false);
}
