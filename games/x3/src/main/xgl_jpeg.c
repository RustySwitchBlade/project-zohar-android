#include "common.h"
#include "shared.h"
#include "main/xgl_jpeg.h"
#include "x3_picture.h"
#include "engine/zgs_vec.h"
#include "zohar/zr.h"

int x3_F2I(float value);
float x3_I2F(int value);

/*
 * The game's baseline JPEG decoder and encoder.
 *
 * The decoder stores pixels in the caller's buffer, and every caller in the game gives one
 * and shows the pixels itself. The encoder reads a rectangle of picture memory: the
 * finished frame for a snapshot, or the reduced copy of it for a save thumbnail. The port
 * gets those pixels from x3_picture_read.
 *
 * The transforms and the color conversion work on floats. Products and sums are kept as
 * separate operations in the original order, each with its own rounding.
 */
#pragma STDC FP_CONTRACT OFF

/* JPEG block geometry: 8x8 coefficient blocks, six per MCU (up to four Y, then Cb, Cr). */
#define JPEG_BLOCK_DIM 8
#define JPEG_BLOCK_COEFFS (JPEG_BLOCK_DIM * JPEG_BLOCK_DIM)
#define JPEG_MCU_BLOCKS 6
#define JPEG_BLOCK_CB 4
#define JPEG_BLOCK_CR 5
#define JPEG_MCU_PIXELS 16
/* One decoded pixel is a float Y/Cb/Cr triple, and a 16-pixel MCU row holds 48 floats. */
#define JPEG_YUV_ROW_FLOATS (JPEG_MCU_PIXELS * 3)
#define JPEG_LEVEL_SHIFT 128.0f
#define JPEG_IDCT_SCALE 0.125f

/* The SOF sampling factors (H << 4 | V) of each JpegSamplingMode are JPEG_SAMPLING_FACTORS_*. */
/* Component order in the scan and in the DC predictor array. */
typedef enum JpegComponent { JPEG_COMPONENT_Y, JPEG_COMPONENT_CB, JPEG_COMPONENT_CR } JpegComponent;
#define JPEG_SAMPLING_FACTORS_444 0x11
#define JPEG_SAMPLING_FACTORS_422 0x21
#define JPEG_SAMPLING_FACTORS_420 0x22

/* Marker bytes that follow the 0xFF prefix. */
#define JPEG_MARKER_PREFIX 0xFF
#define JPEG_MARKER_SOF0 0xC0
#define JPEG_MARKER_DHT 0xC4
#define JPEG_MARKER_RST0 0xD0
#define JPEG_MARKER_SOI 0xD8
#define JPEG_MARKER_EOI 0xD9
#define JPEG_MARKER_SOS 0xDA
#define JPEG_MARKER_DQT 0xDB
#define JPEG_MARKER_DRI 0xDD

/* Huffman tables: 16 code lengths. Decoder uses a 10-bit fast lookup table with canonical fallback. */
#define JPEG_HUFF_LENGTHS 16
#define JPEG_HUFF_FAST_BITS 10
#define JPEG_HUFF_FAST_SIZE (1 << JPEG_HUFF_FAST_BITS)
#define JPEG_HUFF_DC_SYMBOLS 16
#define JPEG_HUFF_AC_SYMBOLS 256
#define JPEG_HUFF_LENGTH_END 0xFE
#define JPEG_HUFF_TABLE_END 0xFF
#define JPEG_DHT_DC_LUMA 0x00
#define JPEG_DHT_DC_CHROMA 0x01
#define JPEG_DHT_AC_LUMA 0x10
#define JPEG_AC_ZRL 0xF0 /* 16 zeros in a row */
#define JPEG_ZRL_RUN 16

/* Layout of headerALL, the canned JFIF/DQT/SOF0/DHT/SOS header copied to the start of each encoded image. */
#define JPEG_HEADER_SIZE 0x26F
#define JPEG_HEADER_DENSITY_OFFSET 14
#define JPEG_HEADER_DQT_LUMA_OFFSET 25
#define JPEG_HEADER_DQT_CHROMA_OFFSET 94
#define JPEG_HEADER_SOF_SIZE_OFFSET 163 /* height, width, then component sampling at +6 */
#define JPEG_HEADER_DHT_DC_LUMA_OFFSET 0xB6
#define JPEG_HEADER_DHT_AC_LUMA_OFFSET 0xD7
#define JPEG_HEADER_DHT_DC_CHROMA_OFFSET 0x18E
#define JPEG_HEADER_DHT_AC_CHROMA_OFFSET 0x1AF
/* JFIF density fields are these numerators divided by the image height and width. */
#define JPEG_DENSITY_HEIGHT_NUMERATOR 0xAF00
#define JPEG_DENSITY_WIDTH_NUMERATOR 0xFA00

/* JFIF RGB -> YCbCr matrix. */
#define JPEG_Y_FROM_R 0.299f
#define JPEG_Y_FROM_G 0.587f
#define JPEG_Y_FROM_B 0.114f
#define JPEG_CB_FROM_R -0.16874f
#define JPEG_CB_FROM_G -0.33126f
#define JPEG_CB_FROM_B 0.5f
#define JPEG_CR_FROM_R 0.5f
#define JPEG_CR_FROM_G -0.41869f
#define JPEG_CR_FROM_B -0.08131f

/* IJG-style quality to quantizer scaling. */
#define JPEG_QUALITY_MAX 100.0f
#define JPEG_QUALITY_KNEE 50.0f
#define JPEG_QUALITY_LOW_NUMERATOR 5000.0f
#define JPEG_QUALITY_HIGH_BASE 200.0f
#define JPEG_QUANT_ROUNDING 50.0f
#define JPEG_PERCENT_SCALE 0.01f
/* Bytes per staged RGBA texel / RGB555 pixel. */
#define JPEG_RGBA_BYTES 4
#define JPEG_RGB555_BYTES 2
/* Unbounded crop limit. */
#define JPEG_NO_LIMIT 0x7FFF
#define JPEG_QUANT_MAX 255

typedef struct JpegYuvPixel {
    float luminance;
    float firstChroma;
    float secondChroma;
    u8 unmodeled_0c[4];
} JpegYuvPixel;

typedef struct JpegHuffCode {
    u16 code;
    s16 length;
} JpegHuffCode;

/* A Huffman table buffer is written as code/length entries for the encoder and as
   code/symbol pairs with 0xFE/0xFF boundaries for the decoder. */
typedef union JpegHuffDcTable {
    JpegHuffCode encode[32];
    s16 decode[64];
} JpegHuffDcTable;

typedef union JpegHuffAcTable {
    JpegHuffCode encode[512];
    s16 decode[1024];
} JpegHuffAcTable;

/* Fast canonical Huffman decode table: direct lookup for codes up to JPEG_HUFF_FAST_BITS
 * bits (packed as (length << 8) | symbol, 0 when longer) and canonical range tables for
 * 1..16-bit codes. */
typedef struct JpegHuffFastTable {
    u16 fast[JPEG_HUFF_FAST_SIZE];
    int maxCode[JPEG_HUFF_LENGTHS + 1];
    int valOffset[JPEG_HUFF_LENGTHS + 1];
    u8 symbols[JPEG_HUFF_AC_SYMBOLS];
} JpegHuffFastTable;

/* Six 8x8 float blocks of MCU coefficients, addressed flat or block by block. */
typedef union JpegMcuPlanes {
    float planes[JPEG_MCU_BLOCKS * JPEG_BLOCK_COEFFS];
    float blocks[JPEG_MCU_BLOCKS][JPEG_BLOCK_DIM][JPEG_BLOCK_DIM];
} JpegMcuPlanes;

/* One 4 KiB buffer read as YUV pixels, as float planes, and as quantized int blocks. */
typedef union JpegDecodedYuv {
    JpegYuvPixel pixels[JPEG_MCU_PIXELS * JPEG_MCU_PIXELS];
    float floats[JPEG_MCU_PIXELS * JPEG_MCU_PIXELS * 3];
    int blocks[16][JPEG_BLOCK_COEFFS];
} JpegDecodedYuv;

/*
 * The codec work area. The original kept it in the processor's scratch memory, with the
 * staged pixels of one MCU behind it. It is one static object here, so the codec serves one
 * request at a time, as before.
 *
 * The two quantization arrays stay next to each other: a DQT segment with more than one
 * table runs from the first into the second, as it did in the original.
 */
typedef struct JpegWork {
    float luminanceQuantization[JPEG_BLOCK_COEFFS];
    float chrominanceQuantization[JPEG_BLOCK_COEFFS];
    /* The encoder's quantizers as bytes, for the header of the file. */
    u8 luminanceQuantizers[JPEG_BLOCK_COEFFS];
    u8 chrominanceQuantizers[JPEG_BLOCK_COEFFS];
    u8 *buffer;
    int outputPosition;
    signed char bitsRemaining;
    u8 bufferedByte;
    u64 bitBuffer;
    int bitCount;
    int samplingMode;
    short imageWidth;
    short imageHeight;
    short maximumX;
    short maximumY;
    int rowBytes;
    JpegHuffDcTable luminanceDcCodes;
    JpegHuffDcTable chrominanceDcCodes;
    JpegHuffAcTable luminanceAcCodes;
    JpegHuffAcTable chrominanceAcCodes;
    JpegHuffFastTable luminanceDcFast;
    JpegHuffFastTable chrominanceDcFast;
    JpegHuffFastTable luminanceAcFast;
    JpegHuffFastTable chrominanceAcFast;
    float idct_block[JPEG_BLOCK_DIM][JPEG_BLOCK_DIM];
    float idct_stage[JPEG_BLOCK_DIM];
    int dcPredictors[3];
    JpegDecodedYuv decodedYuvPixels;
    JpegMcuPlanes decodedMcuPlanes;
    u32 restart_interval;
    u32 restart_interval_plus_one;
    int colorScaleMode;
    float luminanceScale;
    float firstChromaScale;
    float secondChromaScale;
    float redScale;
    float greenScale;
    float blueScale;
    /* The rows of the inverse transform for the first and the second pass, and the rows of
     * the color matrix. StartOfScan fills them. */
    float idctFirstPass[JPEG_BLOCK_DIM][4];
    float idctSecondPass[JPEG_BLOCK_DIM][4];
    float colorMatrix[4][4];
    /* The RGBA texels of the MCU being stored, rows of the MCU's width. */
    u8 staging[JPEG_MCU_PIXELS * JPEG_MCU_PIXELS * JPEG_RGBA_BYTES];
} JpegWork;

extern const float x3_dctOddWeight1;
extern const float x3_dctOddWeight3;
extern const float x3_dctOddWeight5;
extern const float x3_dctOddWeight7;
extern const float x3_dctEvenWeight2;
extern const float x3_dctEvenWeight6;
extern const float x3_dctNegativeOddWeight7;
extern const float x3_dctNegativeOddWeight5;
extern const float x3_dctNegativeOddWeight3;
extern const float x3_dctNegativeOddWeight1;
extern const float x3_dctNegativeEvenWeight6;
extern const float x3_dctNegativeEvenWeight2;

static u8 *StartOfScan(u8 *segment, void *requestAddress);

static void PutBits(u16 code, int length);
static int GetBit(void);

static u8 headerALL[JPEG_HEADER_SIZE];

static u8 LQTableOrg_1[JPEG_BLOCK_COEFFS];

static u8 CQTableOrg_2[JPEG_BLOCK_COEFFS];

static float ffdct_0[8][8];

static float imm0_3[32];

static u32 imm1_4[24];

static JpegWork work_area;
static JpegWork *sw = &work_area;

/* Names the picture of a decode without destination buffer for x3_picture_image. */
static const char direct_picture_key = 0;

static u8 ZigZag[JPEG_BLOCK_COEFFS];

static u8 ZigZag[JPEG_BLOCK_COEFFS] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                       12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                       35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                       58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static float ffdct_0[8][8] = {{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f},
                              {1.3870400190353394f, 1.175879955291748f, 0.78569501638412476f, 0.27589899301528931f,
                               -0.27589899301528931f, -0.78569501638412476f, -1.175879955291748f, -1.3870400190353394f},
                              {1.3065600395202637f, 0.54119598865509033f, -0.54119598865509033f, -1.3065600395202637f,
                               -1.3065600395202637f, -0.54119598865509033f, 0.54119598865509033f, 1.3065600395202637f},
                              {1.175879955291748f, -0.27589899301528931f, -1.3870400190353394f, -0.78569501638412476f,
                               0.78569501638412476f, 1.3870400190353394f, 0.27589899301528931f, -1.175879955291748f},
                              {1.0f, -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f},
                              {0.78569501638412476f, -1.3870400190353394f, 0.27589899301528931f, 1.175879955291748f,
                               -1.175879955291748f, -0.27590000629425049f, 1.3870400190353394f, -0.78569400310516357f},
                              {0.54119598865509033f, -1.3065600395202637f, 1.3065600395202637f, -0.54119598865509033f,
                               -0.54119598865509033f, 1.3065600395202637f, -1.3065600395202637f, 0.54119598865509033f},
                              {0.27589899301528931f, -0.78569501638412476f, 1.175879955291748f, -1.3870400190353394f,
                               1.3870400190353394f, -1.175879955291748f, 0.78569400310516357f, -0.27589800953865051f}};

/*
 * The one-dimensional inverse transform as eight rows of four lanes. Rows 0 to 3 take the
 * even-indexed coefficients c0, c2, c4, c6 and rows 4 to 7 the odd-indexed c1, c3, c5, c7.
 */
static float imm0_3[32] = {1.0f,
                           1.0f,
                           0.0f,
                           0.0f,
                           0.0f,
                           0.0f,
                           1.3065600395202637f,
                           0.54119598865509033f,
                           1.0f,
                           -1.0f,
                           0.0f,
                           0.0f,
                           0.0f,
                           0.0f,
                           0.54119598865509033f,
                           -1.3065600395202637f,
                           1.3870400190353394f,
                           1.175879955291748f,
                           0.78569501638412476f,
                           0.27589899301528931f,
                           1.175879955291748f,
                           -0.27589899301528931f,
                           -1.3870400190353394f,
                           -0.78569501638412476f,
                           0.78569501638412476f,
                           -1.3870400190353394f,
                           0.27589899301528931f,
                           1.175879955291748f,
                           0.27589899301528931f,
                           -0.78569501638412476f,
                           1.175879955291748f,
                           -1.3870400190353394f};

/*
 * Six rows of four lanes for the color conversion. Rows 0 to 3 are floats, given by their
 * bits: the factors of Y (1, 1, 1, 0), of Cb (0, -0.34414, 1.772, 0), of Cr (1.402,
 * -0.71414, 0, 0) and the constant (128, 128, 128, 0). Rows 4 and 5 are the integer limits
 * 0 and 255 of the channels.
 */
static u32 imm1_4[24] = {1065353216U, 1065353216U, 1065353216U, 0U, 0U,          3199218462U, 1071829221U, 0U,
                         1068725436U, 3208040929U, 0U,          0U, 1124073472U, 1124073472U, 1124073472U, 0U,
                         0U,          0U,          0U,          0U, 255U,        255U,        255U,        255U};

static u8 LQTableOrg_1[JPEG_BLOCK_COEFFS] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                                             14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                                             18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                                             49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};

static u8 CQTableOrg_2[JPEG_BLOCK_COEFFS] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                                             24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                             99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                             99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

static u8 headerALL[JPEG_HEADER_SIZE] = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x64, 0x00, 0x7D, 0x00,
    0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x01, 0xFF, 0x00,
    0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
    0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00,
    0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62,
    0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
    0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85,
    0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
    0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
    0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
    0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00,
    0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04,
    0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31,
    0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09,
    0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A,
    0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A,
    0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
    0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8,
    0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
    0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00};

/*
 * Splits YUV float pixels into the 8x8 planes of one MCU for the given sampling
 * mode. Input rows hold sixteen consecutive Y/U/V float triples. Luma planes are
 * level-shifted by 128, and subsampled chroma planes are averaged over their pixels.
 */
static void ConvertYUV2MCU(float *planes, const float *pixels, int samplingMode) {
    int row;
    int column;

    switch (samplingMode) {
    case JPEG_SAMPLING_444:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                planes[row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3] - JPEG_LEVEL_SHIFT;
                planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 1];
                planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 2];
            }
        }
        return;
    case JPEG_SAMPLING_422:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                planes[row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3] - JPEG_LEVEL_SHIFT;
                planes[JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 24] - JPEG_LEVEL_SHIFT;
                planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    (pixels[row * JPEG_YUV_ROW_FLOATS + column * 6 + 1] +
                     pixels[row * JPEG_YUV_ROW_FLOATS + column * 6 + 4]) *
                    0.5f;
                planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    (pixels[row * JPEG_YUV_ROW_FLOATS + column * 6 + 2] +
                     pixels[row * JPEG_YUV_ROW_FLOATS + column * 6 + 5]) *
                    0.5f;
            }
        }
        return;
    case JPEG_SAMPLING_420:
    default:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                planes[row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3] - JPEG_LEVEL_SHIFT;
                planes[JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 24] - JPEG_LEVEL_SHIFT;
                planes[2 * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 384] - JPEG_LEVEL_SHIFT;
                planes[3 * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    pixels[row * JPEG_YUV_ROW_FLOATS + column * 3 + 408] - JPEG_LEVEL_SHIFT;
                planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    (pixels[row * 96 + column * 6 + 1] + pixels[row * 96 + column * 6 + 4] +
                     pixels[row * 96 + column * 6 + 49] + pixels[row * 96 + column * 6 + 52]) *
                    0.25f;
                planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column] =
                    (pixels[row * 96 + column * 6 + 2] + pixels[row * 96 + column * 6 + 5] +
                     pixels[row * 96 + column * 6 + 50] + pixels[row * 96 + column * 6 + 53]) *
                    0.25f;
            }
        }
        break;
    }
}

/*
 * Forward 8x8 DCT of a float block, in place. The first pass transforms each
 * row into work->idct_block, the second transforms each column back into block.
 */
static void FFDCT(float *block) {
    JpegWork *work = sw;
    float oddWeight1 = x3_dctOddWeight1;
    float oddWeight3 = x3_dctOddWeight3;
    float oddWeight5 = x3_dctOddWeight5;
    float oddWeight7 = x3_dctOddWeight7;
    float evenWeight2 = x3_dctEvenWeight2;
    float evenWeight6 = x3_dctEvenWeight6;
    float negativeOddWeight7 = x3_dctNegativeOddWeight7;
    float negativeOddWeight5 = x3_dctNegativeOddWeight5;
    float negativeOddWeight3 = x3_dctNegativeOddWeight3;
    float negativeOddWeight1 = x3_dctNegativeOddWeight1;
    float negativeEvenWeight6 = x3_dctNegativeEvenWeight6;
    float negativeEvenWeight2 = x3_dctNegativeEvenWeight2;
    float (*bottomRow)[8];
    float *lastCoefficient;
    const float *samples;
    int coordinate;
    int frequency;

    for (coordinate = 0; coordinate < 8; coordinate++) {
        samples = block + coordinate * 8;
        lastCoefficient = &work->idct_block[coordinate][7];
        lastCoefficient[-7] =
            samples[0] + samples[1] + samples[2] + samples[3] + samples[4] + samples[5] + samples[6] + samples[7];
        lastCoefficient[-6] = samples[0] * oddWeight1 + samples[1] * oddWeight3 + samples[2] * oddWeight5 +
                              samples[3] * oddWeight7 + samples[4] * negativeOddWeight7 +
                              samples[5] * negativeOddWeight5 + samples[6] * negativeOddWeight3 +
                              samples[7] * negativeOddWeight1;
        lastCoefficient[-5] = samples[0] * evenWeight2 + samples[1] * evenWeight6 + samples[2] * negativeEvenWeight6 +
                              samples[3] * negativeEvenWeight2 + samples[4] * negativeEvenWeight2 +
                              samples[5] * negativeEvenWeight6 + samples[6] * evenWeight6 + samples[7] * evenWeight2;
        lastCoefficient[-4] = samples[0] * oddWeight3 + samples[1] * negativeOddWeight7 +
                              samples[2] * negativeOddWeight1 + samples[3] * negativeOddWeight5 +
                              samples[4] * oddWeight5 + samples[5] * oddWeight1 + samples[6] * oddWeight7 +
                              samples[7] * negativeOddWeight3;
        lastCoefficient[-3] =
            samples[0] - samples[1] - samples[2] + samples[3] + samples[4] - samples[5] - samples[6] + samples[7];
        lastCoefficient[-2] = samples[0] * oddWeight5 + samples[1] * negativeOddWeight1 + samples[2] * oddWeight7 +
                              samples[3] * oddWeight3 + samples[4] * negativeOddWeight3 +
                              samples[5] * negativeOddWeight7 + samples[6] * oddWeight1 +
                              samples[7] * negativeOddWeight5;
        lastCoefficient[-1] = samples[0] * evenWeight6 + samples[1] * negativeEvenWeight2 + samples[2] * evenWeight2 +
                              samples[3] * negativeEvenWeight6 + samples[4] * negativeEvenWeight6 +
                              samples[5] * evenWeight2 + samples[6] * negativeEvenWeight2 + samples[7] * evenWeight6;
        lastCoefficient[0] = samples[0] * oddWeight7 + samples[1] * negativeOddWeight5 + samples[2] * oddWeight3 +
                             samples[3] * negativeOddWeight1 + samples[4] * oddWeight1 +
                             samples[5] * negativeOddWeight3 + samples[6] * oddWeight5 +
                             samples[7] * negativeOddWeight7;
    }

    /* Second pass: transform each column of the intermediate block into block. */
    bottomRow = &work->idct_block[7];
    for (coordinate = 0; coordinate < 8; coordinate++) {
        block[coordinate] = (bottomRow[-7][coordinate] + bottomRow[-6][coordinate] + bottomRow[-5][coordinate] +
                             bottomRow[-4][coordinate] + bottomRow[-3][coordinate] + bottomRow[-2][coordinate] +
                             bottomRow[-1][coordinate] + bottomRow[0][coordinate]) *
                            0.125f;
        for (frequency = 1; frequency < 8; frequency++) {
            block[frequency * 8 + coordinate] =
                (bottomRow[-7][coordinate] * ffdct_0[frequency][0] + bottomRow[-6][coordinate] * ffdct_0[frequency][1] +
                 bottomRow[-5][coordinate] * ffdct_0[frequency][2] + bottomRow[-4][coordinate] * ffdct_0[frequency][3] +
                 bottomRow[-3][coordinate] * ffdct_0[frequency][4] + bottomRow[-2][coordinate] * ffdct_0[frequency][5] +
                 bottomRow[-1][coordinate] * ffdct_0[frequency][6] + bottomRow[0][coordinate] * ffdct_0[frequency][7]) *
                0.125f;
        }
    }
}

/* Quantizes 64 coefficients: each is scaled by its reciprocal and rounded away from zero. */
static void Quantize(int *quantized, const float *coefficients, const float *reciprocals) {
    float coefficient;
    float reciprocal;
    float scaled;
    int index;

    for (index = JPEG_BLOCK_COEFFS - 1; index >= 0; index--) {
        coefficient = *coefficients;
        coefficients++;
        reciprocal = *reciprocals;
        reciprocals++;
        scaled = coefficient * reciprocal;
        if (coefficient < 0.0f) {
            scaled -= 0.5f;
        } else {
            scaled += 0.5f;
        }
        *quantized = x3_F2I(scaled);
        quantized++;
    }
}

/*
 * Builds the 64 quantizers for one component from a quality value (clamped to
 * 1..100), scaling the luminance or chrominance base table. Stores the quantizers
 * as bytes and their reciprocals as floats.
 */
static void RebuildQuantizeTable(u8 *quantizers, float *reciprocals, int chrominance, int quality) {
    const u8 *original;
    float *reciprocalDest;
    float scale;
    int index;
    int value;

    if (chrominance == 0) {
        original = LQTableOrg_1;
    } else {
        original = CQTableOrg_2;
    }
    scale = (float)quality;
    if (scale <= 0.0f) {
        scale = 1.0f;
    }
    if (scale > JPEG_QUALITY_MAX) {
        scale = JPEG_QUALITY_MAX;
    }
    if (scale < JPEG_QUALITY_KNEE) {
        scale = zgs_console_div(JPEG_QUALITY_LOW_NUMERATOR, scale);
    } else {
        scale = JPEG_QUALITY_HIGH_BASE - 2.0f * scale;
    }
    reciprocalDest = reciprocals;
    for (index = 0; index < JPEG_BLOCK_COEFFS; index++) {
        value = x3_F2I(((float)original[index] * scale + JPEG_QUANT_ROUNDING) * JPEG_PERCENT_SCALE);
        if (value <= 0) {
            value = 1;
        }
        if (value >= JPEG_QUANT_MAX + 1) {
            value = JPEG_QUANT_MAX;
        }
        quantizers[index] = value;
        *reciprocalDest++ = zgs_console_div(1.0f, x3_I2F(value));
    }
}

/* Appends the low length bits of code to the output, stuffing a 0x00 after each 0xFF byte. */
static void PutBits(u16 code, int length) {
    u8 *output = sw->buffer;
    int bits = code;
    int bufferedBits;
    JpegWork *work;

    if (length != 0) {
        bits &= (1 << length) - 1;
        while (length + sw->bitsRemaining >= 8) {
            sw->bufferedByte |= bits >> (length + sw->bitsRemaining - 8);
            output[sw->outputPosition] = sw->bufferedByte;
            if (sw->bufferedByte == JPEG_MARKER_PREFIX) {
                sw->outputPosition++;
                output[sw->outputPosition] = 0;
            }
            work = sw;
            bufferedBits = work->bitsRemaining;
            work->bitsRemaining = 0;
            length = length + bufferedBits - 8;
            work->outputPosition++;
            sw->bufferedByte = 0;
        }
        if (length > 0) {
            sw->bufferedByte |= bits << (8 - sw->bitsRemaining - length);
            sw->bitsRemaining += length;
        }
    }
}

/*
 * Encodes one DC difference: its size category through the Huffman table, then
 * the magnitude bits (one's complement for negative values).
 */
static void EncodeDc(int value, JpegHuffCode *table) {
    int magnitude;
    int negative;
    int remaining;
    int length;
    u16 bits;

    magnitude = value;
    if (magnitude == 0) {
        PutBits(table[0].code, table[0].length);
        return;
    }
    negative = 0;
    if (magnitude < 0) {
        negative = 1;
        magnitude = -magnitude;
    }
    remaining = magnitude;
    length = 0;
    while (remaining != 0) {
        remaining >>= 1;
        length++;
    }
    PutBits(table[length].code, table[length].length);
    if (negative) {
        bits = ~magnitude & 0xFFFF;
    } else {
        bits = magnitude & 0xFFFF;
    }
    PutBits(bits, length);
}

/*
 * Encodes one AC coefficient. runIndex is the zero-run times 16. A zero value
 * emits the table entry at runIndex instead (EOB or ZRL, as used by HuffmanEncode).
 */
static void EncodeAc(int value, int runIndex, JpegHuffCode *table) {
    int magnitude;
    int negative;
    int remaining;
    int length;
    u16 bits;

    magnitude = value;
    if (magnitude == 0) {
        PutBits(table[runIndex].code, table[runIndex].length);
        return;
    }

    negative = 0;
    if (magnitude < 0) {
        negative = 1;
        magnitude = -magnitude;
    }

    remaining = magnitude;
    length = 0;
    while (remaining != 0) {
        remaining >>= 1;
        length++;
    }

    PutBits(table[length + runIndex].code, table[length + runIndex].length);

    if (negative) {
        bits = ~magnitude & 0xFFFF;
    } else {
        bits = magnitude & 0xFFFF;
    }
    PutBits(bits, length);
}

/* Huffman-encodes one quantized 8x8 block in zigzag order: the DC difference, then the AC runs. */
static void HuffmanEncode(int *coefficients, JpegHuffCode *dcCodes, JpegHuffCode *acCodes, int *previousDc) {
    short difference;
    short value;
    short zeroRun;
    int index;

    zeroRun = 0;
    index = 1;
    difference = (short)(coefficients[0] - *previousDc);
    *previousDc += difference;
    EncodeDc(difference, dcCodes);

    for (;;) {
        value = (short)coefficients[ZigZag[index]];
        index++;
        if (value == 0) {
            if (index >= JPEG_BLOCK_COEFFS) {
                EncodeAc(0, 0, acCodes);
                break;
            }
            zeroRun++;
        } else {
            while (zeroRun >= JPEG_ZRL_RUN) {
                EncodeAc(0, JPEG_AC_ZRL, acCodes);
                zeroRun -= JPEG_ZRL_RUN;
            }
            EncodeAc(value, zeroRun * 16, acCodes);
            if (index >= JPEG_BLOCK_COEFFS) {
                break;
            }
            zeroRun = 0;
        }
    }
}

/*
 * Builds canonical Huffman codes into table from a DHT segment body: 16 code-length
 * counts followed by the symbols.
 */
static void ExtractHuffmanTableSub(JpegHuffCode *table, const u8 *symbols, int tableSize) {
    const u8 *counts;
    int code;
    s16 length;
    int lengthsRemaining;
    int symbolsRemaining;
    JpegHuffCode *entry;

    memset(table, 0, tableSize * 4);
    counts = symbols;
    code = 0;
    length = 1;
    symbols += JPEG_HUFF_LENGTHS;
    for (lengthsRemaining = JPEG_HUFF_LENGTHS - 1; lengthsRemaining >= 0; lengthsRemaining--) {
        symbolsRemaining = *counts++;
        while (symbolsRemaining-- > 0) {
            entry = &table[*symbols++];
            entry->code = code;
            code = (code + 1) & 0xFFFF;
            entry->length = length;
        }
        code = (code * 2) & 0xFFFE;
        length++;
    }
}

/*
 * Encodes the request's rectangle of picture memory as a baseline JPEG into
 * request->outputBuffer and stores the byte count in request->outputSize.
 * The image is taken one MCU at a time and converted from RGB to YCbCr.
 *
 * The rectangle is read once, rounded up to whole MCUs, before anything is written. The
 * original read MCU by MCU while it encoded, from memory that did not change meanwhile.
 * Returns -1 with an output size of 0 when the pixels cannot be read.
 */
int x3_xglJpegEncode(JpegEncodeRequest *request) {
    u8 *header;
    u8 *outputBuffer;
    int y;
    int x;
    int row;
    int column;
    int i;
    int mcuWidth;
    int mcuHeight;
    int quotient;
    u8 *frame;
    int frameWidth;
    int frameHeight;

    switch (request->samplingMode) {
    case JPEG_SAMPLING_444:
        mcuWidth = JPEG_BLOCK_DIM;
        mcuHeight = mcuWidth;
        break;
    case JPEG_SAMPLING_422:
        mcuWidth = JPEG_MCU_PIXELS;
        mcuHeight = JPEG_BLOCK_DIM;
        break;
    case JPEG_SAMPLING_420:
    default:
        mcuWidth = JPEG_MCU_PIXELS;
        mcuHeight = mcuWidth;
        break;
    }

    /* The pixels of every MCU of the rectangle, 4 bytes each in the order red, green, blue,
     * alpha. The last MCUs of a row or column may reach past the rectangle, as the
     * original's reads did. */
    request->outputSize = 0;
    if (request->width <= 0 || request->height <= 0) {
        return -1;
    }
    frameWidth = (request->width + mcuWidth - 1) / mcuWidth * mcuWidth;
    frameHeight = (request->height + mcuHeight - 1) / mcuHeight * mcuHeight;
    frame = malloc((size_t)frameWidth * frameHeight * JPEG_RGBA_BYTES);
    if (frame == 0) {
        return -1;
    }
    if (x3_picture_read(request->frameBufferBase, request->originX, request->originY, frameWidth, frameHeight, frame) != 0) {
        free(frame);
        return -1;
    }

    /* Quantizer and Huffman tables, then the canned header with the image size. */
    sw->rowBytes = request->width * 3;
    RebuildQuantizeTable(sw->luminanceQuantizers, sw->luminanceQuantization, 0, request->luminanceQuality);
    RebuildQuantizeTable(sw->chrominanceQuantizers, sw->chrominanceQuantization, 1, request->chrominanceQuality);
    ExtractHuffmanTableSub(sw->luminanceDcCodes.encode, headerALL + JPEG_HEADER_DHT_DC_LUMA_OFFSET,
                           JPEG_HUFF_DC_SYMBOLS);
    ExtractHuffmanTableSub(sw->chrominanceDcCodes.encode, headerALL + JPEG_HEADER_DHT_DC_CHROMA_OFFSET,
                           JPEG_HUFF_DC_SYMBOLS);
    ExtractHuffmanTableSub(sw->luminanceAcCodes.encode, headerALL + JPEG_HEADER_DHT_AC_LUMA_OFFSET,
                           JPEG_HUFF_AC_SYMBOLS);
    ExtractHuffmanTableSub(sw->chrominanceAcCodes.encode, headerALL + JPEG_HEADER_DHT_AC_CHROMA_OFFSET,
                           JPEG_HUFF_AC_SYMBOLS);

    sw->buffer = request->outputBuffer;
    sw->bitsRemaining = 0;
    sw->bufferedByte = 0;
    __builtin_memcpy(sw->buffer, headerALL, JPEG_HEADER_SIZE);

    sw->outputPosition = JPEG_HEADER_SIZE;
    header = sw->buffer + JPEG_HEADER_DENSITY_OFFSET;
    quotient = JPEG_DENSITY_HEIGHT_NUMERATOR / request->height;
    header[1] = quotient;
    header[0] = quotient >> 8;
    quotient = JPEG_DENSITY_WIDTH_NUMERATOR / request->width;
    header[3] = quotient;
    header[2] = quotient >> 8;

    header = sw->buffer + JPEG_HEADER_DQT_LUMA_OFFSET;
    for (i = 0; i < JPEG_BLOCK_COEFFS; i++) {
        *header = sw->luminanceQuantizers[ZigZag[i]];
        header++;
    }
    header = sw->buffer + JPEG_HEADER_DQT_CHROMA_OFFSET;
    for (i = 0; i < JPEG_BLOCK_COEFFS; i++) {
        *header = sw->chrominanceQuantizers[ZigZag[i]];
        header++;
    }

    switch (request->samplingMode) {
    case JPEG_SAMPLING_444: i = JPEG_SAMPLING_FACTORS_444; break;
    case JPEG_SAMPLING_422: i = JPEG_SAMPLING_FACTORS_422; break;
    case JPEG_SAMPLING_420:
    default: i = JPEG_SAMPLING_FACTORS_420; break;
    }
    header = sw->buffer + JPEG_HEADER_SOF_SIZE_OFFSET;
    header[0] = request->height >> 8;
    header[1] = request->height;
    header[2] = request->width >> 8;
    header[3] = request->width;
    header[6] = i;

    sw->dcPredictors[JPEG_COMPONENT_CR] = 0;
    sw->dcPredictors[JPEG_COMPONENT_CB] = 0;
    sw->dcPredictors[JPEG_COMPONENT_Y] = 0;

    /* Per MCU: take its rectangle of the picture, convert to YUV, transform, quantize and encode.
     * The original read each rectangle from picture memory with an image transfer, 3 bytes
     * per pixel. Here the rectangle comes out of the picture read above. */
    for (y = 0; y < request->height; y += mcuHeight) {
        for (x = 0; x < request->width; x += mcuWidth) {
            for (row = 0; row < mcuHeight; row++) {
                u8 *rgb = frame + ((size_t)(y + row) * frameWidth + x) * JPEG_RGBA_BYTES;
                float *pixel = sw->decodedYuvPixels.floats + row * JPEG_YUV_ROW_FLOATS;
                for (column = 0; column < mcuWidth; column++) {
                    float red = x3_I2F(rgb[0]);
                    float green = x3_I2F(rgb[1]);
                    float blue = x3_I2F(rgb[2]);

                    pixel[0] = red * JPEG_Y_FROM_R + green * JPEG_Y_FROM_G + blue * JPEG_Y_FROM_B;
                    pixel[1] = red * JPEG_CB_FROM_R + green * JPEG_CB_FROM_G + blue * JPEG_CB_FROM_B;
                    pixel[2] = red * JPEG_CR_FROM_R + green * JPEG_CR_FROM_G + blue * JPEG_CR_FROM_B;
                    rgb += JPEG_RGBA_BYTES;
                    pixel += 3;
                }
            }

            ConvertYUV2MCU(sw->decodedMcuPlanes.planes, sw->decodedYuvPixels.floats, request->samplingMode);

            switch (request->samplingMode) {
            case JPEG_SAMPLING_444:
                FFDCT(sw->decodedMcuPlanes.planes + 0);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS);
                Quantize(sw->decodedYuvPixels.blocks[0], sw->decodedMcuPlanes.planes + 0, sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                HuffmanEncode(sw->decodedYuvPixels.blocks[0], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CB]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CR]);
                break;
            case JPEG_SAMPLING_422:
                FFDCT(sw->decodedMcuPlanes.planes + 0);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS);
                Quantize(sw->decodedYuvPixels.blocks[0], sw->decodedMcuPlanes.planes + 0, sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[1], sw->decodedMcuPlanes.planes + JPEG_BLOCK_COEFFS,
                         sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                HuffmanEncode(sw->decodedYuvPixels.blocks[0], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[1], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CB]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CR]);
                break;
            case JPEG_SAMPLING_420:
            default:
                FFDCT(sw->decodedMcuPlanes.planes + 0);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + 2 * JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + 3 * JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS);
                FFDCT(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS);
                Quantize(sw->decodedYuvPixels.blocks[0], sw->decodedMcuPlanes.planes + 0, sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[1], sw->decodedMcuPlanes.planes + JPEG_BLOCK_COEFFS,
                         sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[2], sw->decodedMcuPlanes.planes + 2 * JPEG_BLOCK_COEFFS,
                         sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[3], sw->decodedMcuPlanes.planes + 3 * JPEG_BLOCK_COEFFS,
                         sw->luminanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                Quantize(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR],
                         sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS, sw->chrominanceQuantization);
                HuffmanEncode(sw->decodedYuvPixels.blocks[0], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[1], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[2], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[3], sw->luminanceDcCodes.encode, sw->luminanceAcCodes.encode,
                              &sw->dcPredictors[JPEG_COMPONENT_Y]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CB], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CB]);
                HuffmanEncode(sw->decodedYuvPixels.blocks[JPEG_BLOCK_CR], sw->chrominanceDcCodes.encode,
                              sw->chrominanceAcCodes.encode, &sw->dcPredictors[JPEG_COMPONENT_CR]);
                break;
            }
        }
    }

    /* Flush the partial byte, then write the EOI marker. */
    if (sw->bitsRemaining != 0) {
        sw->buffer[sw->outputPosition] = sw->bufferedByte;
        sw->outputPosition++;
    }
    sw->buffer[sw->outputPosition] = JPEG_MARKER_PREFIX;
    sw->buffer[sw->outputPosition + 1] = JPEG_MARKER_EOI;
    sw->outputPosition += 2;
    request->outputSize = sw->outputPosition;
    free(frame);
    return 0;
}

/* A DRI marker carries a big-endian restart interval in bytes 2 and 3.
 * The parser stores that value and its successor in the work area,
 * then returns the pointer 4 bytes past the marker. */
static void *DefineRestartInterval(void *marker) {
    u8 *segment = marker;
    JpegWork *work = sw;
    u32 interval;

    interval = (segment[2] << 8) + segment[3];
    work->restart_interval = interval;
    work->restart_interval_plus_one = interval + 1;
    return segment + 4;
}

/* Reads a DQT segment into the luminance (table ID 0) or chrominance quantizer array as 64 floats for each table in the
 * segment, one after the other. Returns the position after the segment. */
static u8 *DefineQuantizeTable(u8 *marker) {
    u8 *segmentCursor;
    u8 tableId;
    u16 segmentBytesRemaining;
    float *quantTable;
    int coefficientIndex;

    segmentCursor = marker;
    segmentBytesRemaining = (segmentCursor[0] << 8) + segmentCursor[1] - 2;
    segmentCursor += 2;
    do {
        tableId = segmentCursor[0];
        segmentCursor++;
        if (tableId == 0) {
            quantTable = sw->luminanceQuantization;
        } else {
            quantTable = sw->chrominanceQuantization;
        }
        for (coefficientIndex = 63; coefficientIndex >= 0; coefficientIndex--) {
            *quantTable = x3_I2F(*segmentCursor);
            segmentCursor++;
            quantTable++;
        }
        segmentBytesRemaining -= 65;
    } while (segmentBytesRemaining != 0);
    return segmentCursor;
}

/*
 * Reads an SOF0 segment: image height and width, and the first component's
 * sampling factors, which select the sampling mode. Returns the position after the segment.
 */
static u8 *StartOfFrame(u8 *segment) {
    JpegWork *work = sw;
    int width;

    work->imageHeight = segment[4] + (segment[3] << 8);
    width = segment[6] + (segment[5] << 8);
    work->imageWidth = width;
    work->rowBytes = (short)width * 3;
    switch (segment[9]) {
    case JPEG_SAMPLING_FACTORS_444: work->samplingMode = JPEG_SAMPLING_444; break;
    case JPEG_SAMPLING_FACTORS_422: work->samplingMode = JPEG_SAMPLING_422; break;
    case JPEG_SAMPLING_FACTORS_420:
    default: work->samplingMode = JPEG_SAMPLING_420; break;
    }
    return segment + ((segment[0] << 8) + segment[1]);
}

/*
 * Reads a DHT segment into the fast canonical decode tables. Returns the position after
 * the segment.
 */
static u8 *DefineHuffmanTable(u8 *segment) {
    JpegWork *work;
    u8 *cursor = segment;
    u8 *end = cursor + ((cursor[0] << 8) + cursor[1]);
    u8 *counts;
    JpegHuffFastTable *fastTable;
    int code;
    int length;
    int count;
    int symIndex;

    cursor += 2;
    if (cursor < end) {
        work = sw;
        do {
            switch (*cursor) {
            case JPEG_DHT_DC_LUMA: fastTable = &work->luminanceDcFast; break;
            case JPEG_DHT_DC_CHROMA: fastTable = &work->chrominanceDcFast; break;
            case JPEG_DHT_AC_LUMA: fastTable = &work->luminanceAcFast; break;
            default: fastTable = &work->chrominanceAcFast; break;
            }
            cursor++;
            memset(fastTable->fast, 0, sizeof(fastTable->fast));
            code = 0;
            symIndex = 0;
            counts = cursor;
            cursor += JPEG_HUFF_LENGTHS;
            for (length = 1; length <= JPEG_HUFF_LENGTHS; length++) {
                count = *counts++;
                if (count > 0) {
                    fastTable->valOffset[length] = symIndex - code;
                    while (count-- > 0) {
                        u8 symbol = *cursor++;
                        if (symIndex < JPEG_HUFF_AC_SYMBOLS) {
                            fastTable->symbols[symIndex] = symbol;
                        }
                        if (length <= JPEG_HUFF_FAST_BITS) {
                            int shift = JPEG_HUFF_FAST_BITS - length;
                            int start = code << shift;
                            int fill = 1 << shift;
                            if (start >= 0 && start + fill <= JPEG_HUFF_FAST_SIZE) {
                                u16 packed = (u16)((length << 8) | symbol);
                                int j;
                                for (j = 0; j < fill; j++) {
                                    fastTable->fast[start + j] = packed;
                                }
                            }
                        }
                        symIndex++;
                        code++;
                    }
                    fastTable->maxCode[length] = code - 1;
                } else {
                    fastTable->maxCode[length] = -1;
                    fastTable->valOffset[length] = 0;
                }
                code <<= 1;
            }
        } while (cursor < end);
    }
    return cursor;
}

/*
 * Refills the MSB-aligned 64-bit buffer up to at least 57 bits, unstuffing 0xFF 0x00
 * sequences and stopping before any non-stuffed 0xFF marker (such as RSTn or EOI) so
 * marker positions stay exact.
 */
static inline void jpeg_refill(u8 **ptr_io, u64 *buf_io, int *count_io) {
    u8 *ptr = *ptr_io;
    u64 buf = *buf_io;
    int count = *count_io;

    while (count <= 56) {
        u8 b = *ptr;
        if (b == JPEG_MARKER_PREFIX) {
            if (ptr[1] == 0) {
                ptr += 2;
            } else {
                break;
            }
        } else {
            ptr++;
        }
        buf |= (u64)b << (56 - count);
        count += 8;
    }
    *ptr_io = ptr;
    *buf_io = buf;
    *count_io = count;
}

/*
 * Single-bit fallback matching the original byte-by-byte reader (skipping the byte after
 * any 0xFF) if a stream reads past a marker boundary.
 */
static int jpeg_get_bit_slow(u8 **ptr_io, u64 *buf_io, int *count_io) {
    if (*count_io == 0) {
        u8 *ptr = *ptr_io;
        u8 value = *ptr++;
        if (value == JPEG_MARKER_PREFIX) {
            ptr++;
        }
        *ptr_io = ptr;
        *buf_io = (u64)value << 56;
        *count_io = 8;
    }
    {
        int bit = (int)(*buf_io >> 63);
        *buf_io <<= 1;
        (*count_io)--;
        return bit;
    }
}

/* Decodes one canonical Huffman symbol using the fast table, with canonical fallback for
 * codes longer than JPEG_HUFF_FAST_BITS or near a marker boundary. */
static inline int jpeg_decode_huff(const JpegHuffFastTable *table, u8 **ptr_io, u64 *buf_io, int *count_io) {
    u64 buf;
    int count;
    u16 entry;
    int len;
    int code;

    if (*count_io < 16) {
        jpeg_refill(ptr_io, buf_io, count_io);
    }
    buf = *buf_io;
    count = *count_io;
    entry = table->fast[buf >> (64 - JPEG_HUFF_FAST_BITS)];
    len = entry >> 8;
    if (len != 0 && len <= count) {
        *buf_io = buf << len;
        *count_io = count - len;
        return entry & 0xFF;
    }

    code = 0;
    for (len = 1; len <= JPEG_HUFF_LENGTHS; len++) {
        if (*count_io > 0) {
            code = (code << 1) | (int)(*buf_io >> 63);
            *buf_io <<= 1;
            (*count_io)--;
        } else {
            code = (code << 1) | jpeg_get_bit_slow(ptr_io, buf_io, count_io);
        }
        if (code <= table->maxCode[len]) {
            int idx = code + table->valOffset[len];
            if (idx >= 0 && idx < JPEG_HUFF_AC_SYMBOLS) {
                return table->symbols[idx];
            }
            return 0;
        }
    }
    return 0;
}

/* Reads `bits` (1..15) magnitude bits and sign-extends per JPEG baseline encoding. */
static inline int jpeg_receive_extend(int bits, u8 **ptr_io, u64 *buf_io, int *count_io) {
    u32 raw;

    if (bits <= 0 || bits > 30) {
        return 0;
    }
    if (*count_io < bits) {
        jpeg_refill(ptr_io, buf_io, count_io);
    }
    if (*count_io >= bits) {
        raw = (u32)(*buf_io >> (64 - bits));
        *buf_io <<= bits;
        *count_io -= bits;
    } else {
        int remaining = bits;
        raw = 0;
        while (remaining-- > 0) {
            raw = (raw << 1) | (u32)jpeg_get_bit_slow(ptr_io, buf_io, count_io);
        }
    }
    if (raw < (1u << (bits - 1))) {
        return (int)raw - ((1 << bits) - 1);
    }
    return (int)raw;
}

/*
 * Decodes one 8x8 block of a component into dequantized float coefficients in
 * zigzag order. The DC value is coded as a difference from the component's
 * predictor, which is updated.
 */
static void HuffmanDecode(float *coefficients, int component) {
    JpegWork *work = sw;
    const JpegHuffFastTable *dcTable;
    const JpegHuffFastTable *acTable;
    const float *quantization;
    int *predictor;
    u8 *ptr;
    u64 bitBuf;
    int bitCount;
    int value;
    int bits;
    int position;

    switch (component) {
    case JPEG_COMPONENT_Y:
    default:
        dcTable = &work->luminanceDcFast;
        acTable = &work->luminanceAcFast;
        quantization = work->luminanceQuantization;
        break;
    case JPEG_COMPONENT_CB:
    case JPEG_COMPONENT_CR:
        dcTable = &work->chrominanceDcFast;
        acTable = &work->chrominanceAcFast;
        quantization = work->chrominanceQuantization;
        break;
    }

    memset(coefficients, 0, JPEG_BLOCK_COEFFS * sizeof(float));
    ptr = work->buffer;
    bitBuf = work->bitBuffer;
    bitCount = work->bitCount;

    /* DC: size category, then the magnitude bits, added to the predictor. */
    value = 0;
    predictor = &work->dcPredictors[component];
    bits = jpeg_decode_huff(dcTable, &ptr, &bitBuf, &bitCount);
    if (bits != 0) {
        value = jpeg_receive_extend(bits, &ptr, &bitBuf, &bitCount);
    }
    position = 1;
    value += *predictor;
    *predictor = value;
    coefficients[0] = x3_I2F(value) * quantization[0];

    /* AC: run and size symbols until the block is full. Zero runs stay 0.0f from memset. */
    do {
        int symbol = jpeg_decode_huff(acTable, &ptr, &bitBuf, &bitCount);
        if (symbol == 0) {
            break;
        }
        position += symbol >> 4;
        bits = symbol & 0x0F;
        if (position >= JPEG_BLOCK_COEFFS) {
            break;
        }
        if (bits != 0) {
            value = jpeg_receive_extend(bits, &ptr, &bitBuf, &bitCount);
            coefficients[ZigZag[position]] = x3_I2F(value) * quantization[position];
        }
        position++;
    } while (position < JPEG_BLOCK_COEFFS);

    work->buffer = ptr;
    work->bitBuffer = bitBuf;
    work->bitCount = bitCount;
}

/*
 * One half of a line of the inverse transform: the product of a matrix of four rows with
 * four samples, lane by lane. The original ran it as a multiply and three multiply-adds on
 * the accumulator of the vector unit:
 *   acc = row0 * s0,  acc = acc + row1 * s1,  acc = acc + row2 * s2,  out = acc + row3 * s3
 * Each product and each sum is rounded on its own, in this order. The samples are read
 * before the results are stored, so out may be the array of the samples.
 */
static void IdctProduct(float out[4], const float rows[4][4], const float samples[4]) {
    float s0 = samples[0];
    float s1 = samples[1];
    float s2 = samples[2];
    float s3 = samples[3];
    int lane;

    for (lane = 0; lane < 4; lane++) {
        float acc = rows[0][lane] * s0;

        acc = acc + rows[1][lane] * s1;
        acc = acc + rows[2][lane] * s2;
        out[lane] = acc + rows[3][lane] * s3;
    }
}

/*
 * Two-dimensional inverse DCT of one 8x8 block of floating-point coefficients,
 * in place.
 *
 * StartOfScan prepares the one-dimensional transform as two tables of eight rows: the
 * first pass uses the rows as they are and the second pass the same rows scaled by 0.125.
 * A pass is two matrix products per line. The even-indexed samples of the line meet rows
 * 0 to 3 and give the even part of the butterfly:
 *   stage[0] = c0 + c4                       stage[1] = c0 - c4
 *   stage[2] = 1.30656 c2 + 0.541196 c6      stage[3] = 0.541196 c2 - 1.30656 c6
 * The odd-indexed samples meet rows 4 to 7 and give the four odd sums stage[4] to stage[7].
 * The scalar code then combines them into the eight output samples.
 *
 * The first pass reads the columns of the caller's block and writes the rows of
 * the decoder's intermediate block, and the second pass reads the columns of that
 * intermediate block and writes the rows of the caller's block back.
 */
static void FFIDCT(float block[8][8]) {
    float *column;
    float *stage;
    float *line;
    float *out;
    int i;

    stage = sw->idct_stage;

    for (i = 0; i < 8; i++) {
        stage[0] = block[0][i];
        stage[1] = block[2][i];
        stage[2] = block[4][i];
        stage[3] = block[6][i];
        stage[4] = block[1][i];
        stage[5] = block[3][i];
        stage[6] = block[5][i];
        stage[7] = block[7][i];
        IdctProduct(stage, sw->idctFirstPass, stage);
        IdctProduct(stage + 4, sw->idctFirstPass + 4, stage + 4);
        line = sw->idct_block[i];
        line[0] = stage[0] + stage[2] + stage[4];
        line[1] = stage[1] + stage[3] + stage[5];
        line[2] = stage[1] - stage[3] + stage[6];
        line[3] = stage[0] - stage[2] + stage[7];
        line[4] = stage[0] - stage[2] - stage[7];
        line[5] = stage[1] - stage[3] - stage[6];
        line[6] = stage[1] + stage[3] - stage[5];
        line[7] = stage[0] + stage[2] - stage[4];
    }

    for (i = 0; i < 8; i++) {
        column = &sw->idct_block[0][i];
        stage[0] = column[0 * 8];
        stage[1] = column[2 * 8];
        stage[2] = column[4 * 8];
        stage[3] = column[6 * 8];
        stage[4] = column[1 * 8];
        stage[5] = column[3 * 8];
        stage[6] = column[5 * 8];
        stage[7] = column[7 * 8];
        IdctProduct(stage, sw->idctSecondPass, stage);
        IdctProduct(stage + 4, sw->idctSecondPass + 4, stage + 4);
        out = block[i];
        out[0] = stage[0] + stage[2] + stage[4];
        out[1] = stage[1] + stage[3] + stage[5];
        out[2] = stage[1] - stage[3] + stage[6];
        out[3] = stage[0] - stage[2] + stage[7];
        out[4] = stage[0] - stage[2] - stage[7];
        out[5] = stage[1] - stage[3] - stage[6];
        out[6] = stage[1] + stage[3] - stage[5];
        out[7] = stage[0] + stage[2] - stage[4];
    }
}

/*
 * Expands the decoded MCU planes into YUV pixels for the current sampling mode,
 * replicating each subsampled chroma sample over the pixels it covers.
 */
static void ConvertMCU2YUV(void) {
    JpegWork *work = sw;
    float *planes = work->decodedMcuPlanes.planes;
    JpegYuvPixel *pixels = work->decodedYuvPixels.pixels;
    int row;
    int column;

    switch (work->samplingMode) {
    case JPEG_SAMPLING_444:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                pixels[row * JPEG_MCU_PIXELS + column].luminance = planes[row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column].firstChroma =
                    planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column].secondChroma =
                    planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
            }
        }
        return;
    case JPEG_SAMPLING_422:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                pixels[row * JPEG_MCU_PIXELS + column].luminance = planes[row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column + 8].luminance =
                    planes[JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column * 2].firstChroma =
                    pixels[row * JPEG_MCU_PIXELS + column * 2 + 1].firstChroma =
                        planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column * 2].secondChroma =
                    pixels[row * JPEG_MCU_PIXELS + column * 2 + 1].secondChroma =
                        planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
            }
        }
        return;
    case JPEG_SAMPLING_420:
    default:
        for (row = 0; row < JPEG_BLOCK_DIM; row++) {
            for (column = 0; column < JPEG_BLOCK_DIM; column++) {
                pixels[row * JPEG_MCU_PIXELS + column].luminance = planes[row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column + 8].luminance =
                    planes[JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column + 128].luminance =
                    planes[2 * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * JPEG_MCU_PIXELS + column + 136].luminance =
                    planes[3 * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * 32 + column * 2].firstChroma = pixels[row * 32 + column * 2 + 1].firstChroma =
                    pixels[row * 32 + column * 2 + 16].firstChroma = pixels[row * 32 + column * 2 + 17].firstChroma =
                        planes[JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
                pixels[row * 32 + column * 2].secondChroma = pixels[row * 32 + column * 2 + 1].secondChroma =
                    pixels[row * 32 + column * 2 + 16].secondChroma = pixels[row * 32 + column * 2 + 17].secondChroma =
                        planes[JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS + row * JPEG_BLOCK_DIM + column];
            }
        }
        break;
    }
}

/*
 * Converts a width x height block of YUV pixels into staged RGBA texels, 4 bytes each in
 * the order red, green, blue, alpha.
 *
 * The original did this per pixel on the vector unit and with the 128-bit integer
 * instructions. In its order:
 *   1. The matrix product, lane by lane, with one rounding per operation:
 *        acc = row0 * Y,  acc = acc + row1 * Cb,  acc = acc + row2 * Cr,
 *        sum = acc + row3 * 1.0
 *      The rows are (1, 1, 1, 0), (0, -0.34414, 1.772, 0), (1.402, -0.71414, 0, 0) and
 *      (128, 128, 128, 0), so the lanes are red, green, blue and a fourth lane that is
 *      always 0. The 128 is the level shift of the luminance.
 *   2. Each lane to a signed 32-bit integer, truncated toward zero, saturating.
 *   3. The larger of the lane and 0, then the smaller of that and 255 (signed compares).
 *   4. The low byte of each lane packed into one word: red in the low byte, then green,
 *      then blue, then the fourth lane, which makes the alpha byte 0.
 * The fourth lane multiplied the pixel's unused fourth float by 0. The vector unit has no
 * infinity and no not-a-number, so that product was 0 whatever the float held. The alpha
 * byte is written as 0 here without reading it.
 */
static void ConvertYUV2RGB(int width, int height) {
    int row = 0;
    u8 *rgb = sw->staging;

    if (height > 0) {
        do {
            JpegWork *work = sw;
            JpegYuvPixel *pixel = work->decodedYuvPixels.pixels + row * JPEG_MCU_PIXELS;

            if (width > 0) {
                int remaining = width;

                do {
                    int lane;

                    for (lane = 0; lane < 3; lane++) {
                        float sum = work->colorMatrix[0][lane] * pixel->luminance;
                        int value;

                        sum = sum + work->colorMatrix[1][lane] * pixel->firstChroma;
                        sum = sum + work->colorMatrix[2][lane] * pixel->secondChroma;
                        sum = sum + work->colorMatrix[3][lane] * 1.0f;
                        value = zgs_vec_to_fixed(sum, 0);
                        value = value > (int)imm1_4[16 + lane] ? value : (int)imm1_4[16 + lane];
                        value = value < (int)imm1_4[20 + lane] ? value : (int)imm1_4[20 + lane];
                        rgb[lane] = (u8)value;
                    }
                    rgb[3] = 0;
                    remaining--;
                    pixel++;
                    rgb += JPEG_RGBA_BYTES;
                } while (remaining != 0);
            }
            row++;
        } while (row < height);
    }
}

/*
 * Decodes the entropy-coded data of the scan that follows segment, MCU by MCU, into the
 * request's destination, or into a picture drawn into the frame when there is none. Returns
 * the address of the next marker.
 */
static u8 *StartOfScan(u8 *segment, void *requestAddress) {
    JpegDecodeControl *request = requestAddress;
    int mcuWidth;
    int mcuHeight;
    int mcuX;
    int mcuY;
    int texelRow;
    int line;
    int lane;
    u8 *destCursor;
    u8 *stagedRgba;
    u8 *picture = 0;
    int pictureWidth = 0;
    int pictureHeight = 0;

    /*
     * Transform set-up. The original loaded the eight rows of the one-dimensional inverse
     * transform (imm0_3) into the vector unit for the first pass, and the same rows times
     * 0.125 for the second pass. The factor is a power of two, so the products are exact.
     * The rows of the color matrix (imm1_4) were loaded next to them. Both stayed in the
     * registers for the whole scan. Here they are tables of the work area.
     */
    for (line = 0; line < JPEG_BLOCK_DIM; line++) {
        for (lane = 0; lane < 4; lane++) {
            sw->idctFirstPass[line][lane] = imm0_3[line * 4 + lane];
            sw->idctSecondPass[line][lane] = imm0_3[line * 4 + lane] * JPEG_IDCT_SCALE;
        }
    }
    for (line = 0; line < 4; line++) {
        for (lane = 0; lane < 4; lane++) {
            sw->colorMatrix[line][lane] = zgs_vec_bits_float(imm1_4[line * 4 + lane]);
        }
    }

    /* Skip the scan header (length, component count, selectors, spectral range). */
    segment += 12;
    sw->buffer = segment;  /* cursor into the entropy-coded data */
    sw->bitsRemaining = 0; /* bit reader starts byte-aligned */
    sw->bufferedByte = 0;  /* nothing buffered from the stream yet */
    sw->bitBuffer = 0;
    sw->bitCount = 0;
    sw->dcPredictors[JPEG_COMPONENT_CR] = 0;
    sw->dcPredictors[JPEG_COMPONENT_CB] = 0;
    sw->dcPredictors[JPEG_COMPONENT_Y] = 0;

    /* MCU size: 8x8 (mode 0), 16x8 (mode 1) or 16x16 (mode 2). */
    switch (sw->samplingMode) {
    case JPEG_SAMPLING_444:
        mcuWidth = JPEG_BLOCK_DIM;
        mcuHeight = JPEG_BLOCK_DIM;
        break;
    case JPEG_SAMPLING_422:
        mcuWidth = JPEG_MCU_PIXELS;
        mcuHeight = JPEG_BLOCK_DIM;
        break;
    case JPEG_SAMPLING_420:
    default:
        mcuWidth = JPEG_MCU_PIXELS;
        mcuHeight = JPEG_MCU_PIXELS;
        break;
    }

    /*
     * No destination buffer: the original sent each MCU to the picture buffer with an image
     * transfer at the request's origin. The port collects the same MCUs, whole, in one
     * picture and draws it into the frame after the scan. The picture covers every MCU
     * that starts inside the image and inside the crop limit.
     */
    if (request->decodedBuffer == 0 && sw->imageWidth > 0 && sw->imageHeight > 0) {
        int lastX = sw->imageWidth - 1 < sw->maximumX ? sw->imageWidth - 1 : sw->maximumX;
        int lastY = sw->imageHeight - 1 < sw->maximumY ? sw->imageHeight - 1 : sw->maximumY;

        if (lastX >= 0 && lastY >= 0) {
            pictureWidth = (lastX / mcuWidth + 1) * mcuWidth;
            pictureHeight = (lastY / mcuHeight + 1) * mcuHeight;
            picture = calloc((size_t)pictureWidth * pictureHeight, JPEG_RGBA_BYTES);
        }
    }

    /* Decode the image one MCU at a time, left to right, top to bottom. */
    for (mcuY = 0; mcuY < sw->imageHeight; mcuY += mcuHeight) {
        for (mcuX = 0; mcuX < sw->imageWidth; mcuX += mcuWidth) {
            u32 restartPeriod = sw->restart_interval;
            /* A restart interval resets the bit reader and the DC predictors. */
            if (restartPeriod != 0 && --sw->restart_interval_plus_one == 0) {
                sw->restart_interval_plus_one = restartPeriod;
                sw->buffer += 2;       /* step over the RSTn marker */
                sw->bitsRemaining = 0; /* no bits left in the current byte */
                sw->bitBuffer = 0;
                sw->bitCount = 0;
                sw->dcPredictors[JPEG_COMPONENT_CR] = 0;
                sw->dcPredictors[JPEG_COMPONENT_CB] = 0;
                sw->dcPredictors[JPEG_COMPONENT_Y] = 0;
            }

            /* Block order: component 0 (1, 2 or 4 blocks), then components 1 and 2. */
            HuffmanDecode(sw->decodedMcuPlanes.planes, JPEG_COMPONENT_Y);
            if (sw->samplingMode > 0) {
                HuffmanDecode(sw->decodedMcuPlanes.planes + JPEG_BLOCK_COEFFS, JPEG_COMPONENT_Y);
            }
            if (sw->samplingMode == JPEG_SAMPLING_420) {
                HuffmanDecode(sw->decodedMcuPlanes.planes + 2 * JPEG_BLOCK_COEFFS, JPEG_COMPONENT_Y);
                HuffmanDecode(sw->decodedMcuPlanes.planes + 3 * JPEG_BLOCK_COEFFS, JPEG_COMPONENT_Y);
            }
            HuffmanDecode(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CB * JPEG_BLOCK_COEFFS, JPEG_COMPONENT_CB);
            HuffmanDecode(sw->decodedMcuPlanes.planes + JPEG_BLOCK_CR * JPEG_BLOCK_COEFFS, JPEG_COMPONENT_CR);

            /* MCUs that start beyond the crop limit are decoded but not converted or stored. */
            if (mcuX <= sw->maximumX && mcuY <= sw->maximumY) {
                /* Inverse DCT of each decoded 8x8 block, in decode order. */
                FFIDCT(sw->decodedMcuPlanes.blocks[0]);
                if (sw->samplingMode > 0) {
                    FFIDCT(sw->decodedMcuPlanes.blocks[1]);
                }
                if (sw->samplingMode == JPEG_SAMPLING_420) {
                    FFIDCT(sw->decodedMcuPlanes.blocks[2]);
                    FFIDCT(sw->decodedMcuPlanes.blocks[3]);
                }
                FFIDCT(sw->decodedMcuPlanes.blocks[JPEG_BLOCK_CB]);
                FFIDCT(sw->decodedMcuPlanes.blocks[JPEG_BLOCK_CR]);
                /* Gather the IDCT output into per-pixel YUV, then convert to staged RGBA. */
                ConvertMCU2YUV();
                ConvertYUV2RGB(mcuWidth, mcuHeight);

                if (request->decodedBuffer == 0) {
                    /* The whole MCU goes into the picture that is drawn after the scan. */
                    if (picture != 0) {
                        for (texelRow = 0; texelRow < mcuHeight; texelRow++) {
                            memcpy(picture + ((size_t)(mcuY + texelRow) * pictureWidth + mcuX) * JPEG_RGBA_BYTES,
                                   sw->staging + texelRow * (mcuWidth * JPEG_RGBA_BYTES), mcuWidth * JPEG_RGBA_BYTES);
                        }
                    }
                } else if (request->pixelFormat & JPEG_PIXEL_FORMAT_RGB555) {
                    /* 16-bit RGB555 destination: pack each RGBA texel. */
                    for (texelRow = 0; texelRow < mcuHeight; texelRow++) {
                        int texelsLeft;

                        stagedRgba = sw->staging + texelRow * (mcuWidth * JPEG_RGBA_BYTES);
                        destCursor =
                            request->decodedBuffer + ((mcuY + texelRow) * sw->imageWidth + mcuX) * JPEG_RGB555_BYTES;
                        texelsLeft = sw->imageWidth < mcuX + mcuWidth ? sw->imageWidth - mcuX : mcuWidth;
                        for (; texelsLeft > 0; texelsLeft--) {
                            int green555 = (stagedRgba[1] >> 3) << 5;
                            int blue555 = (stagedRgba[2] >> 3) << 10;
                            u16 packed = (u16)((stagedRgba[0] >> 3) + (blue555 + green555));

                            /* The destination is a byte buffer that need not be aligned. */
                            memcpy(destCursor, &packed, JPEG_RGB555_BYTES);
                            destCursor += JPEG_RGB555_BYTES;
                            stagedRgba += JPEG_RGBA_BYTES;
                        }
                    }
                } else {
                    /* 32-bit destination: copy each MCU row with memcpy. */
                    destCursor = request->decodedBuffer + (mcuY * sw->imageWidth + mcuX) * JPEG_RGBA_BYTES;
                    stagedRgba = sw->staging;

                    for (texelRow = 0; texelRow < mcuHeight; texelRow++) {
                        if (sw->imageWidth < mcuX + mcuWidth) {
                            /* Last MCU column: clip the row to the image width. */
                            memcpy(destCursor, stagedRgba, (sw->imageWidth - mcuX) * JPEG_RGBA_BYTES);
                        } else {
                            memcpy(destCursor, stagedRgba, mcuWidth * JPEG_RGBA_BYTES);
                        }
                        destCursor +=
                            sw->imageWidth * JPEG_RGBA_BYTES;     /* advance one destination row (imageWidth texels) */
                        stagedRgba += mcuWidth * JPEG_RGBA_BYTES; /* advance one staged row (mcuWidth texels) */
                    }
                }
            }
        }
    }

    /*
     * The picture of a request without destination: one runtime image, drawn where the
     * transfers put the MCUs, with the state of a plain transfer (the texels replace color
     * and alpha, no blending, no tests). The image belongs to this decoder, so a second
     * such decode replaces the pixels of the first.
     */
    if (picture != 0) {
        ZrImage *image = x3_picture_image(&direct_picture_key, pictureWidth, pictureHeight);

        if (image != 0) {
            zr_image_update(image, picture);
            x3_picture_draw(image, request->originX, request->originY, pictureWidth, pictureHeight, 0, 0);
        }
        free(picture);
    }

    /* Scan for the next marker: a 0xFF that is not a stuffed 0x00 byte. The
     * returned pointer addresses that 0xFF. */
    for (;;) {
        while (*segment++ != JPEG_MARKER_PREFIX) {
        }
        if (*segment != 0) {
            return segment - 1;
        }
    }
}

/*
 * Decodes the JPEG at request->jpegBytes: records the color scale percentages,
 * walks the markers up to EOI or the first RST marker, and writes the image
 * size back to request->imageLimits.
 *
 * The scale percentages are stored in the work area and nothing reads them back, in the
 * original as here: the pixels do not depend on them.
 */
int x3_xglJpegDecode(void *requestAddress) {
    JpegDecodeControl *request = requestAddress;
    JpegWork *work;
    u32 extentBits;
    u8 *cursor;
    u8 marker;
    float yuvPercentScale;
    float rgbPercentScale;
    float chrominanceScale;

    /* The complete dimension pair is zero for an unbounded image. */
    __builtin_memcpy(&extentBits, &request->imageLimits, sizeof(extentBits));
    if (extentBits == 0) {
        work = sw;
        work->maximumY = work->maximumX = JPEG_NO_LIMIT;
    } else {
        work = sw;
        work->maximumX = request->imageLimits.width - 1;
        work->maximumY = request->imageLimits.height - 1;
    }
    work->restart_interval = 0;
    work->colorScaleMode = request->scaleMode;
    work->blueScale = work->greenScale = work->redScale = work->secondChromaScale = work->firstChromaScale =
        work->luminanceScale = 1.0f;

    switch (request->scaleMode) {
    case JPEG_SCALE_YUV:
        yuvPercentScale = JPEG_PERCENT_SCALE;
        sw->luminanceScale = x3_I2F(request->luminancePercent) * yuvPercentScale;
        chrominanceScale = x3_I2F(request->chrominancePercent) * yuvPercentScale;
        sw->firstChromaScale = sw->secondChromaScale = chrominanceScale;
        break;
    case JPEG_SCALE_RGB:
        rgbPercentScale = JPEG_PERCENT_SCALE;
        sw->redScale = x3_I2F(request->redPercent) * rgbPercentScale;
        sw->greenScale = x3_I2F(request->greenPercent) * rgbPercentScale;
        sw->blueScale = x3_I2F(request->bluePercent) * rgbPercentScale;
        break;
    default: break;
    }
    /* Each segment handler returns the position where parsing continues. */
    cursor = request->jpegBytes;
    for (;;) {
        while (*cursor++ != JPEG_MARKER_PREFIX) {
        }
        marker = *cursor;
        if (marker == JPEG_MARKER_RST0 || marker == JPEG_MARKER_EOI)
            break;
        cursor++;
        switch (marker) {
        case JPEG_MARKER_SOI: break;
        case JPEG_MARKER_DRI: cursor = DefineRestartInterval(cursor); break;
        case JPEG_MARKER_DQT: cursor = DefineQuantizeTable(cursor); break;
        case JPEG_MARKER_SOF0: cursor = StartOfFrame(cursor); break;
        case JPEG_MARKER_DHT: cursor = DefineHuffmanTable(cursor); break;
        case JPEG_MARKER_SOS: cursor = StartOfScan(cursor, requestAddress); break;
        default: cursor += (cursor[0] << 8) + cursor[1]; break;
        }
    }
    request->imageLimits.width = sw->imageWidth;
    request->imageLimits.height = sw->imageHeight;
    request->consumedSize = (int)(cursor - request->jpegBytes);
    return 0;
}

/* The weights of the forward transform: cosines of multiples of pi / 16 times the square root of 2. */
const float x3_dctOddWeight1 = 1.3870400190353394f;

const float x3_dctOddWeight3 = 1.175879955291748f;

const float x3_dctOddWeight5 = 0.78569501638412476f;

const float x3_dctOddWeight7 = 0.27589899301528931f;

const float x3_dctEvenWeight2 = 1.3065600395202637f;

const float x3_dctEvenWeight6 = 0.54119598865509033f;

const float x3_dctNegativeOddWeight7 = -0.27589899301528931f;

const float x3_dctNegativeOddWeight5 = -0.78569501638412476f;

const float x3_dctNegativeOddWeight3 = -1.175879955291748f;

const float x3_dctNegativeOddWeight1 = -1.3870400190353394f;

const float x3_dctNegativeEvenWeight6 = -0.54119598865509033f;

const float x3_dctNegativeEvenWeight2 = -1.3065600395202637f;
