#include "common.h"
#include "main/xglDirectQueueRecords.h"

#include "main/poolBlock.h"
#include "main/xc_decode.h"
#include "main/xglCdReadQueue.h"
#include "main/xgl_2.h"
#include "main/xgl_jpeg.h"
#include "x3_picture.h"
#include "x3_ui2d.h"
#include "zohar/zfs.h"

/* Texture loads, the plain picture draws and the screen lines of the direct queue. The original wrote texture,
 * test, blend and vertex registers into the queue; the port loads pictures into the render services (x3_picture.h) and
 * draws through the 2D state (x3_ui2d.h). */

void x3_xglPacketTextureTrans(void *texture);
s32 x3_xglFontScaleAlpha(s32 alpha);

/* The block of texture memory the loose pictures were loaded to. */
#define PICTURE_LOAD_BLOCK 14336
/* The depth of the screen lines: z 0xFFFF00, as near as the font's draws allow. */
#define SCREEN_LINE_DEPTH 0xFFFF00u

/* Sends the texture set textureSet and remembers it in xglLastTextureTransSet. The original added a texture flush,
 * which the port does not need. */
void x3_xglDirectQueueAppendTextureTrans(void *textureSet) {
    x3_xglPacketTextureTrans(textureSet);
    x3_xglLastTextureTransSet = textureSet;
}

/* A JPEG file loader and decoder, no packet work: reads the JPEG bitstream into a pool buffer through the XC load path,
 * then decodes it into the request's destination and frees the buffer. */
void x3_xglJpegLoadDecode(JpegDecodeRequest *jpegRequest) {
    XcLoadCommand jpegDecoder;
    JpegDecodeControl jpegParams;
    void *bitstreamBuffer;

    bitstreamBuffer = x3_poolBlockAlloc(jpegRequest->width * jpegRequest->height);
    x3_xcBlockClear(&jpegDecoder);
    jpegDecoder.buffer = bitstreamBuffer;
    jpegDecoder.key = jpegRequest->decoderSource;
    x3_xcLoadFile(&jpegDecoder);
    x3_xglCdWaitQueueDrain(0, 0, 0);
    memset(&jpegParams, 0, sizeof(JpegDecodeControl));
    jpegParams.jpegBytes = (u8 *)bitstreamBuffer;
    jpegParams.decodedBuffer = (u8 *)jpegRequest->imageDestination;
    x3_xglJpegDecode(&jpegParams);
    x3_poolBlockFree(bitstreamBuffer);
}

/* Shows a decoded picture of width x height 4-byte pixels at the top left of the screen. The original loaded it into
 * texture memory in two halves and drew each as a sprite of 24-bit texels (no alpha of the picture), with the depth
 * test GEQUAL at depth 1 and the normal blend of a constant alpha of 0x80, so it replaced what was there. The port
 * loads it whole and draws the same two halves. */
static struct {
    ZrImage *image;
    uint64_t generation;
    const void *source;
    int width;
    int height;
    unsigned char key[16];
    int valid;
} halvesUploadCache;

void x3_xglImageUploadHalves(ImageUploadRequest *imageRequest) {
    X3DrawVertex corners[2];
    ZrImage *image;
    uint64_t generation;
    s32 halfHeight;
    s32 imageWidth;
    s32 uploadHalf;
    int totalHeight;
    unsigned char key[16];

    halfHeight = imageRequest->height / 2;
    totalHeight = halfHeight * 2;
    imageWidth = imageRequest->width;
    image = x3_picture_image(imageRequest, imageWidth, totalHeight);
    if (image == 0) {
        return;
    }
    generation = x3_picture_image_generation(imageRequest);
    if (imageWidth > 0 && totalHeight > 0 && imageRequest->imageData != 0) {
        zfs_content_key(imageRequest->imageData, (size_t)imageWidth * (size_t)totalHeight * 4, key);
        if (!halvesUploadCache.valid || halvesUploadCache.image != image || generation == 0 ||
            halvesUploadCache.generation != generation || halvesUploadCache.source != imageRequest->imageData ||
            halvesUploadCache.width != imageWidth || halvesUploadCache.height != totalHeight ||
            memcmp(halvesUploadCache.key, key, sizeof(key)) != 0) {
            zr_image_update(image, imageRequest->imageData);
            halvesUploadCache.image = image;
            halvesUploadCache.generation = generation;
            halvesUploadCache.source = imageRequest->imageData;
            halvesUploadCache.width = imageWidth;
            halvesUploadCache.height = totalHeight;
            memcpy(halvesUploadCache.key, key, sizeof(key));
            halvesUploadCache.valid = 1;
        }
    } else {
        zr_image_update(image, imageRequest->imageData);
        halvesUploadCache.valid = 0;
        halvesUploadCache.generation = 0;
    }
    x3_ui2d_scissor(0, 0, 0x1FF, 0x1BF);
    x3_ui2d_test(0, 0, 0, 1, 1, 0, 1, 2);
    x3_ui2d_color(0x80808080u);
    for (uploadHalf = 0; uploadHalf < 2; uploadHalf++) {
        x3_ui2d_vertex(&corners[0], 0x7000, ((uploadHalf * halfHeight) << 4) + 0x7200, 1, 0,
                       (uploadHalf * halfHeight) << 4);
        x3_ui2d_vertex(&corners[1], (imageWidth << 4) + 0x7000, ((uploadHalf * halfHeight + halfHeight) << 4) + 0x7200,
                       1, imageWidth << 4, (uploadHalf * halfHeight + halfHeight) << 4);
        /* PORT: the texels' alpha does not take part (24-bit texels), so the draw is the copy the blend gave. */
        x3_ui2d_draw_image(image, imageWidth, totalHeight, X3_DRAW_SPRITES, 0, corners, 2);
    }
}

/* Loads a width x height picture of 4-byte texels into texture memory at block 14336, where a later draw of the screen
 * (a picture plane) samples it. */
void x3_xglDirectQueueLoadImage(const void *imageData, s32 imageWidth, s32 imageHeight) {
    x3_picture_load(PICTURE_LOAD_BLOCK, imageData, imageWidth, imageHeight);
}

/* Draws a blended two-point line of the screen in the current colour: the points in pixels of the drawing space, with
 * the origin added in 16x fixed point as the original converted them. */
static void screenLine(const FloatPoint *startPoint, const FloatPoint *endPoint, u32 color) {
    X3DrawVertex ends[2];

    x3_ui2d_blend(0, 1, 0, 1, 0x80);
    x3_ui2d_color(color);
    x3_ui2d_vertex(&ends[0], (u32)zgs_console_to_ulong((startPoint->x + 1792.0f) * 16.0f),
                   (u32)zgs_console_to_ulong((startPoint->y + 1824.0f) * 16.0f), SCREEN_LINE_DEPTH, 0, 0);
    x3_ui2d_vertex(&ends[1], (u32)zgs_console_to_ulong((endPoint->x + 1792.0f) * 16.0f),
                   (u32)zgs_console_to_ulong((endPoint->y + 1824.0f) * 16.0f), SCREEN_LINE_DEPTH, 0, 0);
    x3_ui2d_draw(X3_DRAW_LINES, X3_UI2D_BLEND, ends, 2);
}

/* The colour word of whole-number channels. */
static u32 lineColor(s32 red, s32 green, s32 blue, s32 alpha) {
    return (u32)(red & 0xFF) | (u32)(green & 0xFF) << 8 | (u32)(blue & 0xFF) << 16 | (u32)(alpha & 0xFF) << 24;
}

/* Draws a plain two-point screen line (not font text) with the colour alpha scaled by xglFontScaleAlpha. */
void x3_xglDirectQueueLineScaled(FloatPoint startPoint, FloatPoint endPoint, FloatColor color) {
    s32 scaledAlpha;

    scaledAlpha = x3_xglFontScaleAlpha(zgs_console_to_uint(color.alpha) & 0xff);
    screenLine(&startPoint, &endPoint, lineColor((s32)color.red, (s32)color.green, (s32)color.blue, scaledAlpha));
}

/* Same as xglDirectQueueLineScaled (a screen line, despite the font prefix) with a flat colour word (no alpha scaling,
 * the low 32 bits). */
void x3_xglDirectQueueLineFlat(FloatPoint startPoint, FloatPoint endPoint, u64 color) {
    screenLine(&startPoint, &endPoint, (u32)color);
}

XglCamera *x3_xglStudioGetActiveCamera(void);
void x3__CurMatrixSet(Matrix4 *matrix);
void x3__CurSetViewScaleTrans(Vector4 *scale, Vector4 *translation);
int x3__CurRotTransPersClipScreen(ScreenVector4 *screenOut, const Vector4 *point);

/* Projects the two world points through the active camera and draws them as a blended line in the colour, unless either
 * point is clipped. The original wrote them with fog coefficient 1, which leaves the colour as it is. */
void x3_xglDirectQueueAppendWorldLine(DoublewordAlignedVector4 startVector, DoublewordAlignedVector4 endVector,
                                      FloatColor color) {
    XglCamera *camera;
    ScreenVector4 screenPoints[2];
    X3DrawVertex ends[2];

    camera = x3_xglStudioGetActiveCamera();
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    if (x3__CurRotTransPersClipScreen(&screenPoints[0], &startVector) != 0) {
        return;
    }
    if (x3__CurRotTransPersClipScreen(&screenPoints[1], &endVector) != 0) {
        return;
    }
    x3_ui2d_blend(0, 1, 0, 1, 0x80);
    x3_ui2d_color(lineColor((s32)color.red, (s32)color.green, (s32)color.blue, (s32)color.alpha));
    x3_ui2d_vertex(&ends[0], (u32)screenPoints[0].x, (u32)screenPoints[0].y, (u32)screenPoints[0].z, 0, 0);
    x3_ui2d_vertex(&ends[1], (u32)screenPoints[1].x, (u32)screenPoints[1].y, (u32)screenPoints[1].z, 0, 0);
    x3_ui2d_draw(X3_DRAW_LINES, X3_UI2D_BLEND, ends, 2);
}

void *x3_xglLastTextureTransSet = 0;
