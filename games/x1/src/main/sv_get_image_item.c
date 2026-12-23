/*
 * The image mapper of the effect library and the drawing of effect particles.
 *
 * The image mapper keeps forty type lists, one per loaded effect file or pack (see
 * SRS_RES_ of main/srs.h for which list holds what). Registering a file walks its chunks
 * and gives each image, palette, model and script chunk an item of the list. The original
 * also gave each image and palette chunk a place in the texture memory of the graphics chip
 * and sent the chunks there before the particles of the list were drawn. The converter does
 * that offline: the render pack holds, for every effect file, the decoded pictures of the
 * image and palette pairs that the game draws (x1_texture_twin.h of the converter), keyed by
 * the places of the two chunks. Here the places are only counted, and svGetImage finds the
 * resident picture of a pair through x1_effect_image.h.
 *
 * The particles of the effects are drawn through the render services. A sprite particle is
 * handed to the world effects of the render services (zohar/zr_effects.h) as its four corners
 * and its placement in the world, with the camera of the scheduler, and the render services
 * project it as the original's vector unit did. The particles of the 2D pass are placed on the
 * screen and drawn through the 2D interface. Model particles go to the model library as before.
 */
#include "common.h"
#include "main/xgl_studio.h"
#include "main/xgl_camera.h"
#include "main/xgl_render.h"
#include "shared.h"
#include "main/srs.h"
#include "sv_get_image_item.h"
#include "main/m_math.h"
#include "main/nml_model_set.h"
#include "main/sef.h"
#include "main/xgl_light.h"
#include "quadword.h"
#include "x1_effect.h"
#include "x1_effect_image.h"
#include "x1_frame.h"
#include "x1_nml.h"
#include "engine/zgs_vec.h"
#include "x1_item_key.h"
#include "zohar/zr_effects.h"

#include <math.h>
#include <stdint.h>

/* The image mapper: SV_TYPE_LIST_COUNT type lists of SV_ENTRY_COUNT entries. */
#define SV_TYPE_LIST_COUNT 40
#define SV_ENTRY_COUNT 0x100

/* SvTypeListEntry.resourceKind, equal to the chunk kind it was built from. */
enum { SV_RES_CLUT = 3, SV_RES_IMAGE = 4, SV_RES_SCRIPT = 5, SV_RES_MODEL = 6 };

#define SV_BATTLE_IMAGE_SIZE 0x40000 /* buffer for a battle image resource */

/* The particle kinds of SefAnimBlock.renderType. */
#define SV_RENDER_SPRITE 4
#define SV_RENDER_MODEL 6
/* The point code of a line that is drawn in screen space by the 2D pass. */
#define SV_POINT_SCREEN 3
/* Particles drawn between two sends of the collected primitives. */
#define SV_PARTICLE_BATCH 64
/* How a sprite particle is drawn: a textured, blended strip of one color. */
#define SV_PARTICLE_PRIM (SGS_PRIM_STRIP | SGS_PRIM_TEXTURED | SGS_PRIM_BLENDED)
/* Depth of the screen space particles. */
#define SV_PARTICLE_2D_DEPTH 0xFFFFFA
/* The centre of the screen, where the 2D particles are placed from. */
#define SV_SCREEN_CENTER_X 256.0f
#define SV_SCREEN_CENTER_Y 224.0f

/* The primitives one packet collects before it has to draw some of them. */
#define SGS_VERTEX_CAPACITY 4096
#define SGS_PRIMITIVE_CAPACITY 1024
/* Widescreen cover scaling limits and margin tolerance in 4:3 screen space. */
#define SV_EFFECT_COVER_VERTICES 64
#define SV_EFFECT_COVER_MARGIN (24 * 16)
#define SV_WIDE_COVER_MARGIN 24.0f

/*
 * A type list. The original placed the chunks of the list at a running address in its own
 * area of texture memory: size was where the area started and savedSize the running
 * address, both in words of 4 bytes. The port counts from the start of the area, so size is
 * 0. file is the effect file the list holds and images its resident pictures, opened on
 * first use.
 */
typedef struct SvTypeList {
    int total;
    int size;
    unsigned int savedSize;
    short width;
    short height;
    short entryCount;
    const void *file;
    uint64_t fileKey;
    X1EffectImages *images;
    int imagesTried;
    SvTypeListEntry entries[SV_ENTRY_COUNT];
} SvTypeList;

/* Counters of the draw passes per type list: 3D sprites drawn, 2D sprites found. */
typedef struct SvReferenceImageSlot {
    unsigned int words[2];
} SvReferenceImageSlot;

typedef struct SvImageMapperStorage {
    SvTypeList typeLists[SV_TYPE_LIST_COUNT];
    SvReferenceImageSlot referenceImages[SV_TYPE_LIST_COUNT];
} SvImageMapperStorage;

/*
 * One entry of the working image list svImageListCreate clears and svGetImageItem indexes.
 * Only its address is taken, so its fields stay unmodeled.
 */
typedef struct SvImageItem {
    unsigned char unmodeled_00[0x24];
} SvImageItem;

typedef struct SvImageList {
    unsigned char unmodeled_header[0x1C];
    SvImageItem items[SV_ENTRY_COUNT];
} SvImageList;

/* A texture position of a sprite corner: s and t from 0 to 1, and q. */
typedef struct SvTexturePosition {
    float s;
    float t;
    float q;
    float unused;
} SvTexturePosition;

typedef struct SvSpriteVertex {
    float x;
    float y;
} SvSpriteVertex;

/* What the particle drawers of one line share. */
typedef struct SvParticleDrawContext {
    Matrix4 *place;
    Vector4 *scale;
    const SvTexturePosition *textureCoordinates;
    float scaleMultiplier;
    int drawVariant; /* the word before the line's rotation track: 1, 2 or 4 picks the plane of the sprites */
} SvParticleDrawContext;

typedef struct SvParticleListCfContext {
    SvParticleDrawContext draw;
    int schedulerVariant;
} SvParticleListCfContext;

/* What a primitive the packet collected holds: positions on the screen, or points that the
 * render services project (zr_effects.h), a quad's corners with its placement or a strip's
 * points in the world. */
enum { SGS_SCREEN = 0, SGS_WORLD_QUAD = 1, SGS_WORLD_STRIP = 2 };

/* A primitive the packet collected: its vertices and the state it is drawn with. */
typedef struct SGsPrimitive {
    int first;
    int count;
    int prim;
    ZrState state;
    int world;                /* SGS_SCREEN or SGS_WORLD_ */
    unsigned int effectFlags; /* ZR_EFFECT_ of a world primitive */
    unsigned char scissorFullWidth;
    unsigned char wide2dStretch;
} SGsPrimitive;

/* How a particle blends, by its blend value: the equation and its constant. */
typedef struct SvParticleBlend {
    unsigned char blend;
    unsigned char fixedAlpha;
} SvParticleBlend;

extern Matrix4 x1__invView;
extern int x1__scMslCate;
extern const char x1_imageBmpNameFormat[];
extern const char x1_imageClutNameFormat[];
/* No code in this file reads or writes this matrix. */
extern Matrix4 x1__svViewMtx;

extern Matrix4 x1__svScreenMtx;
extern Matrix4 x1__svViewScreenMtx;
extern float x1_sefAtanTbl[1025];

int x1_svLoadImageList(SvTypeList *typeList);
static void svAnalyzeChunk(SvTypeList *typeList, void *chunkFile);
static SvTypeList *svGetTypeList(int type);
void x1_svImageListDestroy(SvTypeList *typeList);

/*
 * sefDrawSchedulerEffect calls sefClipViewVolume and branches on its result.
 * sefClipViewVolume itself ends in a tail jump to sefClipViewVolumeA (no jal,
 * so its result is whatever sefClipViewVolumeA returns): both are declared
 * non-void here.
 */
static int x1_sefClipViewVolumeA(void *scheduler, const Matrix4 clip[2]);
int x1_sefClipViewVolume(void *scheduler, void *effect);

static void x1_sefDrawSchedulerEffect(int schedulerIndex);

/* Draws the alters whose group (+0x0E) equals layer. */
void x1_sdvDrawAlters(int layer);

void x1_MEfObjExec2nd(void);
static void svDrawSchedulerParticle(void);
extern StudioLight *x1_xglStudioGetLight2(void);
extern Vector4 *x1_MMathApplyMatrix(Vector4 *out, Matrix4 *matrix, const Vector4 *vector);
extern Matrix4 *x1_MMathTranslateMatrix(Matrix4 *out, Matrix4 *matrix, const Vector4 *vector);
extern void *x1_sefGetLineAdr(int lineIndex);
extern float x1_sefGetMatrixScale(float *matrix);
static int svAddImage(SvTypeList *typeList, const X1EffectChunk *chunk);
static int svAddClut(SvTypeList *typeList, const X1EffectChunk *chunk);
static int svAddModel(SvTypeList *typeList, const X1EffectChunk *chunk);
static int svAddScript(SvTypeList *typeList, const X1EffectChunk *chunk);
extern void x1_nmlModelEntryEffect(const void *model);
extern void x1_MEfObjExec1st(void);

void x1_svDrawModel(SefParticle *item, void *place);
void x1_sefDrawParticle2D(SefParticle *particle, SGsPacket *packet, const SvTexturePosition textureCoordinates[4]);
void x1_sefDrawParticle(SefParticle *particle, const Vector4 *position, SGsPacket *packet,
                        SvParticleDrawContext *context);
void x1_sefDrawParticle2(SefParticle *particle, const Vector4 *position, SGsPacket *packet,
                         SvParticleDrawContext *context);
void x1_sefDrawParticleList(SefLineData *effect);
void x1_sefDrawParticleListCf(SefLineData *effect, SvParticleListCfContext *context, SchedulerState *scheduler);

static int _draw3D = 0;

static int _nEffect2D = 0;

static int eft_5 = -1;

SvImageList x1__imageList = {0};

/* Forty type lists followed by forty reference-image slots. */
SvImageMapperStorage x1__imageMapper = {0};

Matrix4 x1__defMatLcMod = {{0.0f}};

Matrix4 x1__defMatLn = {{0.0f}};

const char x1_imageBmpNameFormat[8] = {'%', 's', '.', 'b', 'm', 'p', '\0', '\0'};

const char x1_imageClutNameFormat[8] = {'%', 's', '.', 'c', 'l', 't', '\0', '\0'};

Matrix4 x1__defMatLc = {{0.0f}};

float x1_sefAtanTbl[1025] = {0.0f,
                          0.00097699998877942562f,
                          0.0019529999699443579f,
                          0.0029299999587237835f,
                          0.0039059999398887157f,
                          0.004883000161498785f,
                          0.0058590001426637173f,
                          0.0068359998986124992f,
                          0.0078119998797774315f,
                          0.0087890001013875008f,
                          0.009765000082552433f,
                          0.010742000304162502f,
                          0.011718000285327435f,
                          0.012694999575614929f,
                          0.013670999556779861f,
                          0.014646999537944794f,
                          0.015623999759554863f,
                          0.016599999740719795f,
                          0.017575999721884727f,
                          0.018552999943494797f,
                          0.019528999924659729f,
                          0.020504999905824661f,
                          0.021480999886989594f,
                          0.022456999868154526f,
                          0.023432999849319458f,
                          0.02440899983048439f,
                          0.025384999811649323f,
                          0.026360999792814255f,
                          0.027336999773979187f,
                          0.028312999755144119f,
                          0.029287999495863914f,
                          0.030263999477028847f,
                          0.031239999458193779f,
                          0.032214999198913574f,
                          0.033190999180078506f,
                          0.034166000783443451f,
                          0.035142000764608383f,
                          0.036116998642683029f,
                          0.037092000246047974f,
                          0.038068000227212906f,
                          0.03904300183057785f,
                          0.040017999708652496f,
                          0.040993001312017441f,
                          0.041967999190092087f,
                          0.042941998690366745f,
                          0.043917000293731689f,
                          0.044891998171806335f,
                          0.045866001397371292f,
                          0.046840999275445938f,
                          0.047814998775720596f,
                          0.048788998275995255f,
                          0.049763999879360199f,
                          0.050737999379634857f,
                          0.051711998879909515f,
                          0.052685998380184174f,
                          0.053658999502658844f,
                          0.054632999002933502f,
                          0.05560699850320816f,
                          0.056579999625682831f,
                          0.057553999125957489f,
                          0.058527000248432159f,
                          0.05950000137090683f,
                          0.060472998768091202f,
                          0.061445999890565872f,
                          0.062419001013040543f,
                          0.063391998410224915f,
                          0.064364001154899597f,
                          0.065337002277374268f,
                          0.066308997571468353f,
                          0.067281000316143036f,
                          0.068253003060817719f,
                          0.069224998354911804f,
                          0.070197001099586487f,
                          0.071168996393680573f,
                          0.072140000760555267f,
                          0.07311200350522995f,
                          0.074083000421524048f,
                          0.075053997337818146f,
                          0.076025001704692841f,
                          0.076995998620986938f,
                          0.077967002987861633f,
                          0.078937001526355743f,
                          0.079907998442649841f,
                          0.080877996981143951f,
                          0.081848002970218658f,
                          0.082818001508712769f,
                          0.083788000047206879f,
                          0.084757000207901001f,
                          0.085726998746395111f,
                          0.086695998907089233f,
                          0.087664999067783356f,
                          0.088633999228477478f,
                          0.0896029993891716f,
                          0.090571999549865723f,
                          0.091540001332759857f,
                          0.092509001493453979f,
                          0.093477003276348114f,
                          0.094444997608661652f,
                          0.095412999391555786f,
                          0.096380002796649933f,
                          0.09734799712896347f,
                          0.098315000534057617f,
                          0.099281996488571167f,
                          0.10024899989366531f,
                          0.10121499747037888f,
                          0.10218200087547302f,
                          0.10314799845218658f,
                          0.10411400347948074f,
                          0.10508000105619431f,
                          0.10604599863290787f,
                          0.10701200366020203f,
                          0.1079770028591156f,
                          0.10894200205802917f,
                          0.10990700125694275f,
                          0.11087200045585632f,
                          0.11183600127696991f,
                          0.1128000020980835f,
                          0.11376400291919708f,
                          0.11472799628973007f,
                          0.11569199711084366f,
                          0.11665499955415726f,
                          0.11761900037527084f,
                          0.11858200281858444f,
                          0.11954399943351746f,
                          0.12050700187683105f,
                          0.12146899849176407f,
                          0.12243100255727768f,
                          0.12339299917221069f,
                          0.1243550032377243f,
                          0.12531599402427673f,
                          0.12627799808979034f,
                          0.12723900377750397f,
                          0.12819899618625641f,
                          0.12916000187397003f,
                          0.13011999428272247f,
                          0.13108000159263611f,
                          0.13203999400138855f,
                          0.1329990029335022f,
                          0.13395899534225464f,
                          0.13491800427436829f,
                          0.13587599992752075f,
                          0.13683499395847321f,
                          0.13779300451278687f,
                          0.13875100016593933f,
                          0.1397089958190918f,
                          0.14066599309444427f,
                          0.14162400364875793f,
                          0.14258100092411041f,
                          0.1435369998216629f,
                          0.14449399709701538f,
                          0.14544999599456787f,
                          0.14640599489212036f,
                          0.14736099541187286f,
                          0.14831699430942535f,
                          0.14927199482917786f,
                          0.15022699534893036f,
                          0.15118099749088287f,
                          0.15213599801063538f,
                          0.15309000015258789f,
                          0.15404300391674042f,
                          0.15499700605869293f,
                          0.15594999492168427f,
                          0.15690299868583679f,
                          0.15785500407218933f,
                          0.15880799293518066f,
                          0.1597599983215332f,
                          0.16071100533008575f,
                          0.1616629958152771f,
                          0.16261400282382965f,
                          0.16356499493122101f,
                          0.16451500356197357f,
                          0.16546499729156494f,
                          0.1664150059223175f,
                          0.16736499965190887f,
                          0.16831399500370026f,
                          0.16926300525665283f,
                          0.17021200060844421f,
                          0.17115999758243561f,
                          0.172107994556427f,
                          0.17305600643157959f,
                          0.17400400340557098f,
                          0.17495100200176239f,
                          0.1758980005979538f,
                          0.17684400081634521f,
                          0.17779000103473663f,
                          0.17873600125312805f,
                          0.17968200147151947f,
                          0.1806270033121109f,
                          0.18157200515270233f,
                          0.18251599371433258f,
                          0.18345999717712402f,
                          0.18440400063991547f,
                          0.18534800410270691f,
                          0.18629099428653717f,
                          0.18723399937152863f,
                          0.18817700445652008f,
                          0.18911899626255035f,
                          0.19006100296974182f,
                          0.19100199639797211f,
                          0.19194300472736359f,
                          0.19288399815559387f,
                          0.19382500648498535f,
                          0.19476500153541565f,
                          0.19570499658584595f,
                          0.19664399325847626f,
                          0.19758300483226776f,
                          0.19852200150489807f,
                          0.19946099817752838f,
                          0.2003989964723587f,
                          0.20133599638938904f,
                          0.20227399468421936f,
                          0.20321099460124969f,
                          0.20414699614048004f,
                          0.20508299767971039f,
                          0.20601899921894073f,
                          0.20695500075817108f,
                          0.20789000391960144f,
                          0.2088250070810318f,
                          0.20975899696350098f,
                          0.21069300174713135f,
                          0.21162700653076172f,
                          0.21255999803543091f,
                          0.21349300444126129f,
                          0.21442599594593048f,
                          0.21535800397396088f,
                          0.21628899872303009f,
                          0.21722100675106049f,
                          0.2181520015001297f,
                          0.21908299624919891f,
                          0.22001299262046814f,
                          0.22094300389289856f,
                          0.2218720018863678f,
                          0.22280099987983704f,
                          0.22372999787330627f,
                          0.22465799748897552f,
                          0.22558599710464478f,
                          0.22651399672031403f,
                          0.22744099795818329f,
                          0.22836700081825256f,
                          0.22929400205612183f,
                          0.2302200049161911f,
                          0.23114499449729919f,
                          0.23206999897956848f,
                          0.23299500346183777f,
                          0.23391899466514587f,
                          0.23484300076961517f,
                          0.23576700687408447f,
                          0.23668999969959259f,
                          0.23761199414730072f,
                          0.23853500187397003f,
                          0.23945599794387817f,
                          0.2403780072927475f,
                          0.24129900336265564f,
                          0.24221900105476379f,
                          0.24313999712467194f,
                          0.2440589964389801f,
                          0.24497899413108826f,
                          0.24589799344539642f,
                          0.2468159943819046f,
                          0.24773399531841278f,
                          0.24865199625492096f,
                          0.24956899881362915f,
                          0.25048598647117615f,
                          0.25140199065208435f,
                          0.25231799483299255f,
                          0.25323298573493958f,
                          0.25414898991584778f,
                          0.25506299734115601f,
                          0.25597700476646423f,
                          0.25689101219177246f,
                          0.25780400633811951f,
                          0.25871700048446655f,
                          0.2596299946308136f,
                          0.26054200530052185f,
                          0.26145300269126892f,
                          0.26236400008201599f,
                          0.26327499747276306f,
                          0.26418501138687134f,
                          0.26509499549865723f,
                          0.26600399613380432f,
                          0.26691299676895142f,
                          0.26782101392745972f,
                          0.26872900128364563f,
                          0.26963698863983154f,
                          0.27054399251937866f,
                          0.27145001292228699f,
                          0.27235698699951172f,
                          0.27326199412345886f,
                          0.27416700124740601f,
                          0.27507200837135315f,
                          0.27597600221633911f,
                          0.27687999606132507f,
                          0.27778398990631104f,
                          0.2786870002746582f,
                          0.27958899736404419f,
                          0.28049099445343018f,
                          0.28139200806617737f,
                          0.28229299187660217f,
                          0.28319400548934937f,
                          0.28409400582313538f,
                          0.28499400615692139f,
                          0.28589299321174622f,
                          0.28679099678993225f,
                          0.28769001364707947f,
                          0.28858700394630432f,
                          0.28948500752449036f,
                          0.29038101434707642f,
                          0.29127800464630127f,
                          0.29217299818992615f,
                          0.29306900501251221f,
                          0.2939629852771759f,
                          0.29485800862312317f,
                          0.29575198888778687f,
                          0.29664498567581177f,
                          0.29753801226615906f,
                          0.29842999577522278f,
                          0.29932200908660889f,
                          0.30021399259567261f,
                          0.30110499262809753f,
                          0.30199500918388367f,
                          0.30288499593734741f,
                          0.30377399921417236f,
                          0.30466300249099731f,
                          0.30555200576782227f,
                          0.30643999576568604f,
                          0.30732700228691101f,
                          0.30821400880813599f,
                          0.30910000205039978f,
                          0.30998599529266357f,
                          0.31087198853492737f,
                          0.31175699830055237f,
                          0.31264099478721619f,
                          0.31352499127388f,
                          0.31440898776054382f,
                          0.31529098749160767f,
                          0.31617400050163269f,
                          0.31705600023269653f,
                          0.31793698668479919f,
                          0.31881800293922424f,
                          0.31969800591468811f,
                          0.32057800889015198f,
                          0.32145801186561584f,
                          0.32233598828315735f,
                          0.32321500778198242f,
                          0.32409200072288513f,
                          0.32497000694274902f,
                          0.32584598660469055f,
                          0.32672300934791565f,
                          0.32759800553321838f,
                          0.32847398519515991f,
                          0.32934799790382385f,
                          0.33022201061248779f,
                          0.33109599351882935f,
                          0.3319689929485321f,
                          0.33284199237823486f,
                          0.33371400833129883f,
                          0.33458501100540161f,
                          0.33545601367950439f,
                          0.33632698655128479f,
                          0.33719700574874878f,
                          0.33806601166725159f,
                          0.33893498778343201f,
                          0.33980301022529602f,
                          0.34067100286483765f,
                          0.34153801202774048f,
                          0.34240499138832092f,
                          0.34327098727226257f,
                          0.34413701295852661f,
                          0.34500199556350708f,
                          0.34586700797080994f,
                          0.34673100709915161f,
                          0.3475939929485321f,
                          0.34845700860023499f,
                          0.34931999444961548f,
                          0.35018199682235718f,
                          0.3510429859161377f,
                          0.3519040048122406f,
                          0.35276401042938232f,
                          0.35362398624420166f,
                          0.35448300838470459f,
                          0.35534200072288513f,
                          0.35620000958442688f,
                          0.35705700516700745f,
                          0.35791400074958801f,
                          0.35877099633216858f,
                          0.35962700843811035f,
                          0.36048200726509094f,
                          0.36133700609207153f,
                          0.36219099164009094f,
                          0.36304500699043274f,
                          0.36389800906181335f,
                          0.36474999785423279f,
                          0.36560198664665222f,
                          0.36645400524139404f,
                          0.36730501055717468f,
                          0.36815500259399414f,
                          0.3690049946308136f,
                          0.36985400319099426f,
                          0.37070301175117493f,
                          0.37155100703239441f,
                          0.37239798903465271f,
                          0.3732450008392334f,
                          0.37409201264381409f,
                          0.37493801116943359f,
                          0.37578299641609192f,
                          0.37662801146507263f,
                          0.37747201323509216f,
                          0.37831598520278931f,
                          0.37915900349617004f,
                          0.3800010085105896f,
                          0.38084301352500916f,
                          0.38168400526046753f,
                          0.3825249969959259f,
                          0.38336500525474548f,
                          0.38420501351356506f,
                          0.38504400849342346f,
                          0.38588300347328186f,
                          0.38672098517417908f,
                          0.38755801320075989f,
                          0.38839501142501831f,
                          0.38923099637031555f,
                          0.39006701111793518f,
                          0.39090201258659363f,
                          0.39173600077629089f,
                          0.39256998896598816f,
                          0.39340299367904663f,
                          0.3942359983921051f,
                          0.39506798982620239f,
                          0.39590001106262207f,
                          0.39673098921775818f,
                          0.39756199717521667f,
                          0.3983910083770752f,
                          0.39922100305557251f,
                          0.40005001425743103f,
                          0.40087801218032837f,
                          0.40170499682426453f,
                          0.40253201127052307f,
                          0.40335899591445923f,
                          0.4041840136051178f,
                          0.40501001477241516f,
                          0.40583398938179016f,
                          0.40665799379348755f,
                          0.40748199820518494f,
                          0.40830498933792114f,
                          0.40912699699401855f,
                          0.40994900465011597f,
                          0.4107699990272522f,
                          0.41159000992774963f,
                          0.41240999102592468f,
                          0.41323000192642212f,
                          0.41404899954795837f,
                          0.41486701369285583f,
                          0.41568401455879211f,
                          0.41650098562240601f,
                          0.41731798648834229f,
                          0.41813400387763977f,
                          0.41894900798797607f,
                          0.41976401209831238f,
                          0.4205780029296875f,
                          0.42139101028442383f,
                          0.42220398783683777f,
                          0.4230160117149353f,
                          0.42382800579071045f,
                          0.42463898658752441f,
                          0.42544999718666077f,
                          0.42625999450683594f,
                          0.42706900835037231f,
                          0.4278779923915863f,
                          0.4286859929561615f,
                          0.4294930100440979f,
                          0.43029999732971191f,
                          0.43110701441764832f,
                          0.43191200494766235f,
                          0.43271699547767639f,
                          0.43352198600769043f,
                          0.43432599306106567f,
                          0.43512898683547974f,
                          0.43593201041221619f,
                          0.43673399090766907f,
                          0.43753600120544434f,
                          0.43833699822425842f,
                          0.43913701176643372f,
                          0.43993699550628662f,
                          0.44073599576950073f,
                          0.44153401255607605f,
                          0.44233199954032898f,
                          0.44312998652458191f,
                          0.44392600655555725f,
                          0.44472199678421021f,
                          0.44551798701286316f,
                          0.44631299376487732f,
                          0.4471069872379303f,
                          0.44790101051330566f,
                          0.44869399070739746f,
                          0.44948598742485046f,
                          0.45027801394462585f,
                          0.45107001066207886f,
                          0.45186001062393188f,
                          0.45265001058578491f,
                          0.45344001054763794f,
                          0.45422899723052979f,
                          0.45501700043678284f,
                          0.45580500364303589f,
                          0.45659199357032776f,
                          0.45737800002098083f,
                          0.45816400647163391f,
                          0.45894899964332581f,
                          0.4597339928150177f,
                          0.4605180025100708f,
                          0.46130099892616272f,
                          0.46208399534225464f,
                          0.46286600828170776f,
                          0.4636479914188385f,
                          0.46442899107933044f,
                          0.46520900726318359f,
                          0.46598899364471436f,
                          0.46676799654960632f,
                          0.46754598617553711f,
                          0.46832400560379028f,
                          0.46910101175308228f,
                          0.46987798810005188f,
                          0.47065401077270508f,
                          0.47143000364303589f,
                          0.47220399975776672f,
                          0.47297900915145874f,
                          0.47375199198722839f,
                          0.47452500462532043f,
                          0.47529798746109009f,
                          0.47606900334358215f,
                          0.47683998942375183f,
                          0.4776110053062439f,
                          0.47838100790977478f,
                          0.47914999723434448f,
                          0.47991898655891418f,
                          0.48068699240684509f,
                          0.48145401477813721f,
                          0.48222100734710693f,
                          0.48298799991607666f,
                          0.48375299572944641f,
                          0.48451799154281616f,
                          0.48528298735618591f,
                          0.48604598641395569f,
                          0.48680898547172546f,
                          0.48757201433181763f,
                          0.48833400011062622f,
                          0.48909500241279602f,
                          0.48985600471496582f,
                          0.49061599373817444f,
                          0.49137499928474426f,
                          0.49213400483131409f,
                          0.49289301037788391f,
                          0.49364998936653137f,
                          0.49440699815750122f,
                          0.49516400694847107f,
                          0.49591898918151855f,
                          0.49667400121688843f,
                          0.4974290132522583f,
                          0.49818301200866699f,
                          0.4989359974861145f,
                          0.4996890127658844f,
                          0.50044101476669312f,
                          0.50119197368621826f,
                          0.50194299221038818f,
                          0.50269299745559692f,
                          0.50344300270080566f,
                          0.50419199466705322f,
                          0.5049399733543396f,
                          0.50568801164627075f,
                          0.50643497705459595f,
                          0.50718098878860474f,
                          0.50792700052261353f,
                          0.50867301225662231f,
                          0.50941699743270874f,
                          0.51016098260879517f,
                          0.51090502738952637f,
                          0.51164698600769043f,
                          0.51238900423049927f,
                          0.51313102245330811f,
                          0.51387202739715576f,
                          0.51461201906204224f,
                          0.51535201072692871f,
                          0.516090989112854f,
                          0.51682901382446289f,
                          0.517566978931427f,
                          0.51830399036407471f,
                          0.51904100179672241f,
                          0.51977699995040894f,
                          0.52051198482513428f,
                          0.52124702930450439f,
                          0.52198100090026855f,
                          0.52271497249603271f,
                          0.52344697713851929f,
                          0.52417999505996704f,
                          0.52491098642349243f,
                          0.52564197778701782f,
                          0.52637302875518799f,
                          0.52710199356079102f,
                          0.52783197164535522f,
                          0.52855998277664185f,
                          0.52928799390792847f,
                          0.53001499176025391f,
                          0.53074198961257935f,
                          0.5314679741859436f,
                          0.53219300508499146f,
                          0.53291797637939453f,
                          0.5336419939994812f,
                          0.53436601161956787f,
                          0.53508901596069336f,
                          0.53581100702285767f,
                          0.53653299808502197f,
                          0.5372539758682251f,
                          0.537975013256073f,
                          0.53869402408599854f,
                          0.53941398859024048f,
                          0.54013198614120483f,
                          0.54084998369216919f,
                          0.54156798124313354f,
                          0.54228401184082031f,
                          0.54300099611282349f,
                          0.54371601343154907f,
                          0.54443097114562988f,
                          0.54514497518539429f,
                          0.54585897922515869f,
                          0.54657202959060669f,
                          0.54728400707244873f,
                          0.54799598455429077f,
                          0.54870700836181641f,
                          0.54941797256469727f,
                          0.55012798309326172f,
                          0.55083698034286499f,
                          0.55154597759246826f,
                          0.55225402116775513f,
                          0.55296200513839722f,
                          0.55366802215576172f,
                          0.55437499284744263f,
                          0.55507999658584595f,
                          0.55578500032424927f,
                          0.55649000406265259f,
                          0.55719399452209473f,
                          0.55789697170257568f,
                          0.55859899520874023f,
                          0.55930101871490479f,
                          0.56000298261642456f,
                          0.56070297956466675f,
                          0.56140297651290894f,
                          0.56210297346115112f,
                          0.5628020167350769f,
                          0.56349998712539673f,
                          0.56419801712036133f,
                          0.56489497423171997f,
                          0.56559097766876221f,
                          0.56628698110580444f,
                          0.5669819712638855f,
                          0.56767600774765015f,
                          0.56836998462677002f,
                          0.56906402111053467f,
                          0.56975597143173218f,
                          0.57044899463653564f,
                          0.57113999128341675f,
                          0.57183098793029785f,
                          0.57252097129821777f,
                          0.57321101427078247f,
                          0.57389998435974121f,
                          0.57458800077438354f,
                          0.57527601718902588f,
                          0.57596302032470703f,
                          0.57665002346038818f,
                          0.57733601331710815f,
                          0.57802098989486694f,
                          0.57870602607727051f,
                          0.57938998937606812f,
                          0.58007299900054932f,
                          0.58075600862503052f,
                          0.58143901824951172f,
                          0.58212000131607056f,
                          0.58280098438262939f,
                          0.58348202705383301f,
                          0.58416199684143066f,
                          0.58484101295471191f,
                          0.58552002906799316f,
                          0.58619797229766846f,
                          0.58687502145767212f,
                          0.58755201101303101f,
                          0.58822798728942871f,
                          0.58890300989151001f,
                          0.58957797288894653f,
                          0.59025299549102783f,
                          0.59092700481414795f,
                          0.59160000085830688f,
                          0.59227198362350464f,
                          0.59294402599334717f,
                          0.59361499547958374f,
                          0.59428602457046509f,
                          0.59495598077774048f,
                          0.59562599658966064f,
                          0.59629499912261963f,
                          0.59696298837661743f,
                          0.59763097763061523f,
                          0.59829801321029663f,
                          0.59896397590637207f,
                          0.59962999820709229f,
                          0.60029500722885132f,
                          0.60096001625061035f,
                          0.6016240119934082f,
                          0.60228699445724487f,
                          0.60294997692108154f,
                          0.60361200571060181f,
                          0.60427397489547729f,
                          0.60493499040603638f,
                          0.60559499263763428f,
                          0.60625499486923218f,
                          0.6069139838218689f,
                          0.60757297277450562f,
                          0.60823100805282593f,
                          0.60888797044754028f,
                          0.60954499244689941f,
                          0.61020100116729736f,
                          0.61085700988769531f,
                          0.61151200532913208f,
                          0.61216598749160767f,
                          0.61282002925872803f,
                          0.61347299814224243f,
                          0.61412602663040161f,
                          0.61477798223495483f,
                          0.61542898416519165f,
                          0.61607998609542847f,
                          0.6167299747467041f,
                          0.61738002300262451f,
                          0.61802899837493896f,
                          0.61867702007293701f,
                          0.61932498216629028f,
                          0.61997199058532715f,
                          0.62061899900436401f,
                          0.6212649941444397f,
                          0.6219099760055542f,
                          0.62255501747131348f,
                          0.6231989860534668f,
                          0.62384301424026489f,
                          0.62448602914810181f,
                          0.62512797117233276f,
                          0.6257699728012085f,
                          0.62641102075576782f,
                          0.62705200910568237f,
                          0.62769198417663574f,
                          0.62833201885223389f,
                          0.62897002696990967f,
                          0.62960898876190186f,
                          0.63024598360061646f,
                          0.63088297843933105f,
                          0.63151997327804565f,
                          0.63215601444244385f,
                          0.63279098272323608f,
                          0.6334260106086731f,
                          0.63406002521514893f,
                          0.63469398021697998f,
                          0.63532698154449463f,
                          0.63595902919769287f,
                          0.63659101724624634f,
                          0.63722199201583862f,
                          0.6378520131111145f,
                          0.63848197460174561f,
                          0.63911199569702148f,
                          0.63974100351333618f,
                          0.6403689980506897f,
                          0.64099597930908203f,
                          0.64162302017211914f,
                          0.64225000143051147f,
                          0.6428760290145874f,
                          0.64350098371505737f,
                          0.64412599802017212f,
                          0.64474999904632568f,
                          0.64537298679351807f,
                          0.64599597454071045f,
                          0.64661902189254761f,
                          0.64724099636077881f,
                          0.6478620171546936f,
                          0.64848202466964722f,
                          0.64910197257995605f,
                          0.64972198009490967f,
                          0.6503409743309021f,
                          0.65095901489257812f,
                          0.65157699584960938f,
                          0.65219402313232422f,
                          0.65280997753143311f,
                          0.65342599153518677f,
                          0.65404200553894043f,
                          0.65465700626373291f,
                          0.65527099370956421f,
                          0.6558840274810791f,
                          0.65649700164794922f,
                          0.65710997581481934f,
                          0.65772199630737305f,
                          0.65833300352096558f,
                          0.65894401073455811f,
                          0.65955400466918945f,
                          0.6601639986038208f,
                          0.66077297925949097f,
                          0.66138100624084473f,
                          0.66198897361755371f,
                          0.66259598731994629f,
                          0.66320300102233887f,
                          0.66380900144577026f,
                          0.66441500186920166f,
                          0.66501998901367188f,
                          0.66562402248382568f,
                          0.66622799634933472f,
                          0.66683101654052734f,
                          0.6674339771270752f,
                          0.66803598403930664f,
                          0.66863799095153809f,
                          0.66923898458480835f,
                          0.66983902454376221f,
                          0.67043900489807129f,
                          0.67103797197341919f,
                          0.67163699865341187f,
                          0.67223501205444336f,
                          0.67283302545547485f,
                          0.67343002557754517f,
                          0.6740260124206543f,
                          0.67462199926376343f,
                          0.67521697282791138f,
                          0.6758120059967041f,
                          0.67640602588653564f,
                          0.67699998617172241f,
                          0.67759299278259277f,
                          0.67818498611450195f,
                          0.67877697944641113f,
                          0.67936801910400391f,
                          0.6799589991569519f,
                          0.6805490255355835f,
                          0.68113899230957031f,
                          0.68172800540924072f,
                          0.68231701850891113f,
                          0.68290400505065918f,
                          0.68349200487136841f,
                          0.68407899141311646f,
                          0.6846650242805481f,
                          0.68525099754333496f,
                          0.68583601713180542f,
                          0.6864200234413147f,
                          0.68700498342514038f,
                          0.68758797645568848f,
                          0.68817102909088135f,
                          0.68875300884246826f,
                          0.68933498859405518f,
                          0.68991601467132568f,
                          0.69049698114395142f,
                          0.69107699394226074f,
                          0.69165700674057007f,
                          0.69223600625991821f,
                          0.69281399250030518f,
                          0.69339197874069214f,
                          0.6939690113067627f,
                          0.69454598426818848f,
                          0.69512200355529785f,
                          0.69569802284240723f,
                          0.69627302885055542f,
                          0.69684797525405884f,
                          0.69742202758789062f,
                          0.69799500703811646f,
                          0.69856798648834229f,
                          0.69914102554321289f,
                          0.69971197843551636f,
                          0.70028400421142578f,
                          0.70085400342941284f,
                          0.70142501592636108f,
                          0.70199400186538696f,
                          0.70256298780441284f,
                          0.70313197374343872f,
                          0.70370000600814819f,
                          0.70426702499389648f,
                          0.704833984375f,
                          0.70539999008178711f,
                          0.70596599578857422f,
                          0.70653200149536133f,
                          0.70709598064422607f,
                          0.7076600193977356f,
                          0.70822399854660034f,
                          0.70878702402114868f,
                          0.70934998989105225f,
                          0.7099120020866394f,
                          0.71047300100326538f,
                          0.71103399991989136f,
                          0.71159398555755615f,
                          0.71215397119522095f,
                          0.71271300315856934f,
                          0.71327197551727295f,
                          0.71382999420166016f,
                          0.71438801288604736f,
                          0.71494501829147339f,
                          0.71550202369689941f,
                          0.71605801582336426f,
                          0.71661299467086792f,
                          0.71716797351837158f,
                          0.71772301197052002f,
                          0.7182769775390625f,
                          0.71882998943328857f,
                          0.71938300132751465f,
                          0.71993499994277954f,
                          0.72048699855804443f,
                          0.72103798389434814f,
                          0.72158902883529663f,
                          0.72213900089263916f,
                          0.72268897294998169f,
                          0.72323799133300781f,
                          0.72378599643707275f,
                          0.7243340015411377f,
                          0.72488200664520264f,
                          0.7254289984703064f,
                          0.72597497701644897f,
                          0.72652101516723633f,
                          0.72706598043441772f,
                          0.7276110053062439f,
                          0.72815597057342529f,
                          0.72869902849197388f,
                          0.72924298048019409f,
                          0.72978502511978149f,
                          0.7303280234336853f,
                          0.73086899518966675f,
                          0.73141098022460938f,
                          0.73195099830627441f,
                          0.73249101638793945f,
                          0.73303097486495972f,
                          0.73356997966766357f,
                          0.73410898447036743f,
                          0.7346460223197937f,
                          0.73518401384353638f,
                          0.73572099208831787f,
                          0.73625701665878296f,
                          0.73679298162460327f,
                          0.73732900619506836f,
                          0.73786401748657227f,
                          0.73839801549911499f,
                          0.73893201351165771f,
                          0.73946499824523926f,
                          0.7399979829788208f,
                          0.74053001403808594f,
                          0.7410619854927063f,
                          0.74159300327301025f,
                          0.74212402105331421f,
                          0.74265402555465698f,
                          0.74318397045135498f,
                          0.74371302127838135f,
                          0.74424201250076294f,
                          0.74476999044418335f,
                          0.74529802799224854f,
                          0.74582499265670776f,
                          0.74635201692581177f,
                          0.74687802791595459f,
                          0.74740302562713623f,
                          0.74792802333831787f,
                          0.74845302104949951f,
                          0.74897700548171997f,
                          0.74950098991394043f,
                          0.75002402067184448f,
                          0.75054597854614258f,
                          0.75106799602508545f,
                          0.75159001350402832f,
                          0.75211101770401001f,
                          0.75263100862503052f,
                          0.75315099954605103f,
                          0.75367099046707153f,
                          0.75419002771377563f,
                          0.75470799207687378f,
                          0.7552260160446167f,
                          0.75574398040771484f,
                          0.75626099109649658f,
                          0.75677698850631714f,
                          0.7572929859161377f,
                          0.75780898332595825f,
                          0.7583240270614624f,
                          0.7588379979133606f,
                          0.75935202836990356f,
                          0.75986498594284058f,
                          0.76037800312042236f,
                          0.76089102029800415f,
                          0.76140302419662476f,
                          0.76191401481628418f,
                          0.7624250054359436f,
                          0.76293599605560303f,
                          0.76344597339630127f,
                          0.76395499706268311f,
                          0.76446402072906494f,
                          0.764972984790802f,
                          0.76547998189926147f,
                          0.76598799228668213f,
                          0.7664949893951416f,
                          0.76700097322463989f,
                          0.76750701665878296f,
                          0.76801300048828125f,
                          0.76851797103881836f,
                          0.76902198791503906f,
                          0.76952600479125977f,
                          0.77003002166748047f,
                          0.77053302526473999f,
                          0.77103602886199951f,
                          0.77153801918029785f,
                          0.77203899621963501f,
                          0.77253997325897217f,
                          0.7730410099029541f,
                          0.77354097366333008f,
                          0.77404099702835083f,
                          0.7745400071144104f,
                          0.77503800392150879f,
                          0.77553701400756836f,
                          0.77603399753570557f,
                          0.77653098106384277f,
                          0.77702802419662476f,
                          0.77752399444580078f,
                          0.77802002429962158f,
                          0.77851498126983643f,
                          0.77900999784469604f,
                          0.77950400114059448f,
                          0.77999800443649292f,
                          0.78049099445343018f,
                          0.78098398447036743f,
                          0.78147697448730469f,
                          0.78196799755096436f,
                          0.78245997428894043f,
                          0.7829509973526001f,
                          0.78344100713729858f,
                          0.78393101692199707f,
                          0.78442102670669556f,
                          0.78491002321243286f,
                          0.78539800643920898f};

SGsPacket x1__packet = {.count = 0, .tagIndex = 0, .loopCount = 0, .base = 0};

Matrix4 x1__svViewMtx = {{0.0f}};

Matrix4 x1__svScreenMtx = {{0.0f}};

Matrix4 x1__svViewScreenMtx = {{0.0f}};

static int charID_3;

static int eftCate_4;

static int _nowImage;

/* The storage of the packet's collection and the state its primitives start from. The
 * original wrote its records into the processor's scratchpad and kept the environment in
 * the registers of the graphics chip. */
static Zr2dVertex svPacketVertices[SGS_VERTEX_CAPACITY];
static SGsPrimitive svPacketPrimitives[SGS_PRIMITIVE_CAPACITY];
static ZrState svEnvironment;
static int svEnvironmentSet;
static int svScissorEnable;
static int svScissorFullWidth = 1;
static int16_t svScissor[4];
/* PORT: set while drawing a multi-quad 2D scheduler whose live sprite particles combine to span
 * the full 4:3 width, stretching their horizontal coordinates across a wider picture. */
static int svWide2dStretch;
/* The points of the world primitives, at the places of their vertices, the placements of the
 * world quads, at the places of their primitives, and the camera the collected world primitives
 * are drawn with (svPacketViewUsed: one of them is collected). */
static ZrEffectVertex svPacketPoints[SGS_VERTEX_CAPACITY];
static float svPacketPlaces[SGS_PRIMITIVE_CAPACITY][16];
static ZrViewParams svPacketView;
static int svPacketViewUsed;

static const float _svUnitMatrix[4][4] = {
    {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

/* The texture positions of the four corners of a sprite. */
static const SvTexturePosition stqTbl_004CBEA0[4] = {
    {0.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.0f}};

/*
 * The blends of sprite particles by blend value. The original's table held the values of
 * the blend register: (Cs - Cd) * As + Cd, Cs * As + Cd, Cd - Cs * As, and Cd with a
 * constant of 128 that does not take part.
 */
static const SvParticleBlend alphaTbl_004CBE78[4] = {
    {ZR_BLEND_NORMAL, 0x80}, {ZR_BLEND_ADD, 0x80}, {ZR_BLEND_SUBTRACT, 0x80}, {ZR_BLEND_KEEP, 0x80}};

/*
 * The blend register values of model particles by blend value, which the model library
 * takes as they are: (Cs - Cd) * FIX + Cd, Cs * FIX + Cd and Cd - Cs * FIX, with FIX the
 * particle's alpha above them. The original had three entries and read the word behind
 * them for blend value 3, the first half of _svUnitMatrix (1.0, 0.0).
 */
static const unsigned long long alphaTbl_2[4] = {100ULL, 104ULL, 98ULL, 0x3F800000ULL};

/* ---- The collection of primitives ---- */

static unsigned int svPacketRgba(const unsigned int words[4]) {
    return (words[0] & 0xFFu) | (words[1] & 0xFFu) << 8 | (words[2] & 0xFFu) << 16 | (words[3] & 0xFFu) << 24;
}

/*
 * PORT: scales a 2D screen-space effect primitive on >4:3 pictures when it covers the full 4:3
 * width (or belongs to a multi-quad full-width 2D scheduler), about the 4:3 center so ZR_ANCHOR_CENTRE
 * and camera scissors remain exact. Full-screen overlays (full width and full height) scale both axes
 * uniformly to preserve aspect ratio; horizontal bands and multi-quad partial-width pieces scale X only.
 */
static const Zr2dVertex *svEffectCover(ZrFrame *frame, const Zr2dVertex *vertices, int count, int stretchX,
                                       Zr2dVertex *scaled) {
    int extend = zr_frame_picture_extend(frame);
    int64_t x0;
    int64_t x1;
    int64_t y0;
    int64_t y1;
    int64_t middle_x;
    int64_t middle_y;
    int full_x;
    int full_y;
    double k;
    int i;

    if (extend <= 0 || count <= 0 || count > SV_EFFECT_COVER_VERTICES) {
        return vertices;
    }
    if (!(vertices[0].q > 0.0f)) {
        return vertices;
    }
    x0 = x1 = vertices[0].x;
    y0 = y1 = vertices[0].y;
    for (i = 1; i < count; i++) {
        if (!(vertices[i].q > 0.0f)) {
            return vertices;
        }
        if (vertices[i].x < x0) {
            x0 = vertices[i].x;
        }
        if (vertices[i].x > x1) {
            x1 = vertices[i].x;
        }
        if (vertices[i].y < y0) {
            y0 = vertices[i].y;
        }
        if (vertices[i].y > y1) {
            y1 = vertices[i].y;
        }
    }
    full_x = x0 <= SV_EFFECT_COVER_MARGIN && x1 >= (int64_t)ZR_GAME_WIDTH * 16 - SV_EFFECT_COVER_MARGIN;
    full_y = y0 <= SV_EFFECT_COVER_MARGIN && y1 >= (int64_t)ZR_GAME_HEIGHT * 16 - SV_EFFECT_COVER_MARGIN;
    if (!full_x && !stretchX) {
        return vertices;
    }
    middle_x = (int64_t)(ZR_GAME_WIDTH / 2) * 16;
    middle_y = (int64_t)(ZR_GAME_HEIGHT / 2) * 16;
    k = (double)zr_frame_picture_width(frame) / (double)ZR_GAME_WIDTH;
    for (i = 0; i < count; i++) {
        int64_t sx = middle_x + (int64_t)llround((double)(vertices[i].x - middle_x) * k);

        scaled[i] = vertices[i];
        scaled[i].x = (int32_t)(sx < INT32_MIN ? INT32_MIN : sx > INT32_MAX ? INT32_MAX : sx);
        if (full_x && full_y && !stretchX) {
            int64_t sy = middle_y + (int64_t)llround((double)(vertices[i].y - middle_y) * k);

            scaled[i].y = (int32_t)(sy < INT32_MIN ? INT32_MIN : sy > INT32_MAX ? INT32_MAX : sy);
        }
    }
    return scaled;
}

/* Draws the closed primitives into the frame being built and forgets them. */
static void svPacketDraw(SGsPacket *packet) {
    const ZGameRunArgs *session = x1_frame_session();
    ZrFrame *frame;
    Zr2dVertex scaled[SV_EFFECT_COVER_VERTICES];
    const ZrState *last = 0;
    int i;

    if (packet->primitiveCount == 0 || session == 0 || session->render == 0) {
        packet->primitiveCount = 0;
        return;
    }
    frame = x1_frame_current();
    for (i = 0; i < packet->primitiveCount; i++) {
        const SGsPrimitive *primitive = &packet->primitives[i];
        const Zr2dVertex *vertices = &packet->base[primitive->first];
        int count = primitive->count;
        int v;

        /* A world primitive sets its state only when it draws something. */
        if (primitive->world == SGS_WORLD_QUAD) {
            if (count == 4) {
                unsigned int flags = primitive->effectFlags;

                if (primitive->scissorFullWidth) {
                    flags |= ZR_EFFECT_WIDE_COVER;
                }
                zr_effect_quad(frame, &svPacketView, svPacketPlaces[i], &svPacketPoints[primitive->first], flags,
                               &primitive->state);
            }
            last = 0;
            continue;
        }
        if (primitive->world == SGS_WORLD_STRIP) {
            zr_effect_strip(frame, &svPacketView, &svPacketPoints[primitive->first], count, primitive->effectFlags,
                            &primitive->state);
            last = 0;
            continue;
        }
        if (primitive->scissorFullWidth) {
            vertices = svEffectCover(frame, vertices, count, primitive->wide2dStretch, scaled);
        }
        if (last == 0 || memcmp(last, &primitive->state, sizeof(ZrState)) != 0) {
            zr_2d_set_state(frame, &primitive->state);
            last = &primitive->state;
        }
        switch (primitive->prim & SGS_PRIM_KIND) {
        case SGS_PRIM_LINES: zr_2d_lines(frame, vertices, count & ~1); break;
        case SGS_PRIM_LINE_STRIP:
            for (v = 0; v + 1 < count; v++)
                zr_2d_lines(frame, &vertices[v], 2);
            break;
        case SGS_PRIM_TRIANGLES: zr_2d_triangles(frame, vertices, count - count % 3); break;
        case SGS_PRIM_STRIP: zr_2d_strip(frame, vertices, count); break;
        case SGS_PRIM_FAN: zr_2d_fan(frame, vertices, count); break;
        case SGS_PRIM_SPRITE:
            for (v = 0; v + 1 < count; v += 2)
                zr_2d_sprite(frame, &vertices[v]);
            break;
        default: break;
        }
    }
    packet->primitiveCount = 0;
    svPacketViewUsed = 0;
}

/*
 * Makes room in a full collection: the closed primitives are drawn and the vertices of the
 * open one move to the front. An open primitive that fills the whole collection loses its
 * vertices.
 */
static void svPacketMakeRoom(SGsPacket *packet) {
    int keep = packet->open ? packet->count - packet->tagIndex : 0;
    int open = packet->primitiveCount;
    int viewUsed = svPacketViewUsed;

    svPacketDraw(packet);
    if (keep >= SGS_VERTEX_CAPACITY)
        keep = 0;
    if (keep > 0) {
        memmove(packet->base, &packet->base[packet->tagIndex], (size_t)keep * sizeof(Zr2dVertex));
        memmove(svPacketPoints, &svPacketPoints[packet->tagIndex], (size_t)keep * sizeof(ZrEffectVertex));
    }
    /* The open primitive's record moves to the first place with its vertices. */
    if (packet->open && open > 0 && open < SGS_PRIMITIVE_CAPACITY) {
        packet->primitives[0] = packet->primitives[open];
        memcpy(svPacketPlaces[0], svPacketPlaces[open], sizeof(svPacketPlaces[0]));
    }
    if (packet->open && packet->primitives[0].world != SGS_SCREEN)
        svPacketViewUsed = viewUsed;
    packet->tagIndex = 0;
    packet->count = keep;
}

static void svPacketAddVertex(SGsPacket *packet, const Zr2dVertex *vertex) {
    if (packet->base == 0 || !packet->open)
        return;
    if (packet->count >= SGS_VERTEX_CAPACITY)
        svPacketMakeRoom(packet);
    packet->base[packet->count++] = *vertex;
}

/* A point of the open world primitive. */
static void svPacketAddPoint(SGsPacket *packet, const ZrEffectVertex *point) {
    if (packet->base == 0 || !packet->open)
        return;
    if (packet->count >= SGS_VERTEX_CAPACITY)
        svPacketMakeRoom(packet);
    memset(&packet->base[packet->count], 0, sizeof(Zr2dVertex));
    svPacketPoints[packet->count++] = *point;
}

/* A vertex at a position of the original's drawing space, with the pending texture position
 * and color. */
static void svPacketAddPosition(SGsPacket *packet, unsigned int x, unsigned int y, unsigned int z, int fog) {
    Zr2dVertex vertex = packet->pending;

    vertex.x = (int)(x & 0xFFFFu) - SGS_ORIGIN_X;
    vertex.y = (int)(y & 0xFFFFu) - SGS_ORIGIN_Y;
    vertex.z = z & 0xFFFFFFu;
    vertex.fog = (unsigned char)fog;
    if (vertex.q != 0.0f) {
        vertex.s /= vertex.q;
        vertex.t /= vertex.q;
    } else {
        vertex.q = 1.0f;
    }
    svPacketAddVertex(packet, &vertex);
}

/* The value of the list that comes next. A list of no values counts as sixteen. */
static int svPacketNextRegister(SGsPacket *packet) {
    int count = packet->registerCount != 0 ? packet->registerCount : 16;
    int value = (int)((packet->registers >> (4 * packet->registerIndex)) & 0xF);

    packet->registerIndex = (packet->registerIndex + 1) % count;
    return value;
}

static void svPacketSetUV(SGsPacket *packet, unsigned int u, unsigned int v) {
    int width = packet->imageWidth > 0 ? packet->imageWidth : 1;
    int height = packet->imageHeight > 0 ? packet->imageHeight : 1;

    packet->pending.s = (float)(u & 0x3FFFu) / (float)(width * 16);
    packet->pending.t = (float)(v & 0x3FFFu) / (float)(height * 16);
    packet->pending.q = 1.0f;
}

/* Four words of data, taken as the value of the list that comes next. */
static void svPacketWrite(SGsPacket *packet, const unsigned int words[4]) {
    if (!packet->open)
        return;
    switch (svPacketNextRegister(packet)) {
    case SGS_REG_RGBAQ: packet->pending.rgba = svPacketRgba(words); break;
    case SGS_REG_ST:
        packet->pending.s = x1_bits_float(words[0]);
        packet->pending.t = x1_bits_float(words[1]);
        packet->pending.q = x1_bits_float(words[2]);
        break;
    case SGS_REG_UV: svPacketSetUV(packet, words[0], words[1]); break;
    case SGS_REG_XYZF2: svPacketAddPosition(packet, words[0], words[1], words[2] >> 4, (int)((words[3] >> 4) & 0xFF)); break;
    case SGS_REG_XYZ2: svPacketAddPosition(packet, words[0], words[1], words[2], 255); break;
    default: break;
    }
}

/* Matches the original's SCISSOR_1 from the camera's window (+0x60) so sub-window and
 * letterbox cameras clip effect primitives. Full-frame windows leave scissor off so
 * wide-picture effects are not clipped. The camera's window is in picture coordinates
 * (0..frameWidth), whereas effect states draw with ZR_ANCHOR_CENTRE, so the horizontal
 * origin is shifted by x1_frame_picture_extend(). */
static void svSetCameraScissor(const StudioCamera *camera) {
    Vector4 window;
    int sx0;
    int sy0;
    int sx1;
    int sy1;
    int frameWidth;
    int frameHeight;
    int fullWidth;
    int fullHeight;

    svScissorEnable = 0;
    svScissorFullWidth = 1;
    svScissor[0] = svScissor[1] = svScissor[2] = svScissor[3] = 0;
    if (camera == 0) {
        return;
    }
    x1_xglCameraWindow(camera, &window);
    sx0 = (int)window.x;
    sy0 = (int)window.y;
    sx1 = (int)window.z;
    sy1 = (int)window.w;
    frameWidth = x1_sRender.reso.frame_width > 0 ? x1_sRender.reso.frame_width : x1_frame_picture_width();
    frameHeight = x1_sRender.reso.frame_height > 0 ? x1_sRender.reso.frame_height : ZR_GAME_HEIGHT;
    fullWidth = sx0 <= 0 && sx1 >= frameWidth - 1;
    fullHeight = sy0 <= 0 && sy1 >= frameHeight - 1;
    if (sx1 > sx0 && sy1 > sy0 && !(fullWidth && fullHeight)) {
        int extend = x1_frame_picture_extend();

        if (fullWidth) {
            sx0 = 0;
            sx1 = frameWidth;
        }
        if (fullHeight) {
            sy0 = 0;
            sy1 = frameHeight;
        }
        svScissorEnable = 1;
        svScissorFullWidth = fullWidth;
        svScissor[0] = (int16_t)(sx0 - extend);
        svScissor[1] = (int16_t)sy0;
        svScissor[2] = (int16_t)(sx1 - sx0);
        svScissor[3] = (int16_t)(sy1 - sy0);
    }
}

/* The state of a primitive opened now. */
static void svPacketState(const SGsPacket *packet, int prim, ZrState *state) {
    if (!svEnvironmentSet)
        x1_SGsInitEnv();
    *state = svEnvironment;
    if (svScissorEnable) {
        state->scissor_enable = 1;
        state->scissor[0] = svScissor[0];
        state->scissor[1] = svScissor[1];
        state->scissor[2] = svScissor[2];
        state->scissor[3] = svScissor[3];
    } else {
        state->scissor_enable = 0;
    }
    if ((prim & SGS_PRIM_TEXTURED) && packet->image != 0) {
        state->texture.kind = ZR_TEXTURE_IMAGE;
        state->texture.image = packet->image;
    } else {
        state->texture.kind = ZR_TEXTURE_NONE;
        state->texture.image = 0;
    }
    state->blend = (prim & SGS_PRIM_BLENDED) ? packet->blend : ZR_BLEND_NONE;
    state->fixed_alpha = packet->fixedAlpha;
    state->clamp_u = packet->clampS;
    state->clamp_v = packet->clampT;
    state->fog = (prim & SGS_PRIM_FOGGED) != 0;
}

/* ---- The image mapper ---- */

void *x1_svGetImageItem(int index) {
    return &x1__imageList.items[index];
}

void x1_svImageListCreate(void) {
    memset(&x1__imageList, 0, sizeof(SvImageList));
}

static void svGetImageCacheReset(void);

/*
 * Clears the used flag of every entry, saves the list size as savedSize and resets its
 * counters. The pictures of the list's file are released.
 */
void x1_svImageListDestroy(SvTypeList *typeList) {
    int index;

    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used != 0) {
            typeList->entries[index].used = 0;
            if (typeList->entries[index].resourceKind == SV_RES_MODEL) {
                x1_nml_twin_release_data(typeList->entries[index].data);
            }
        }
    }
    x1_effect_images_close(typeList->images);
    typeList->images = 0;
    typeList->imagesTried = 0;
    typeList->file = 0;
    typeList->fileKey = 0;
    svGetImageCacheReset();

    typeList->savedSize = typeList->size;
    typeList->total = 0;
    typeList->width = 0;
    typeList->height = 0;
    typeList->entryCount = 0;
}

/* Returns the index of the first unused entry of the type list, or -1 when all are used. */
static int svImageListAlloc(SvTypeList *typeList) {
    int index;

    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used == 0) {
            return index;
        }
    }
    return -1;
}

static SvTypeList *svGetTypeList(int type) {
    return &x1__imageMapper.typeLists[type];
}

/* The list an item belongs to, or null for a pointer that is no item of the mapper. */
/* 1-entry MRU lookup cache for x1_svGetImage: consecutive particles of the same effect
 * reuse the same (image, clut) entry pair. Invalidated whenever any type list is rebuilt
 * or destroyed. */
static struct {
    const SvTypeListEntry *image;
    const SvTypeListEntry *clut;
    X1EffectImages *images;
    unsigned short imageBase;
    unsigned short clutBase;
    ZrImage *result;
} sSvGetImageMru;

static void svGetImageCacheReset(void) {
    memset(&sSvGetImageMru, 0, sizeof(sSvGetImageMru));
}

static SvTypeList *svListOfEntry(const SvTypeListEntry *entry) {
    uintptr_t base = (uintptr_t)&x1__imageMapper.typeLists[0];
    uintptr_t ptr = (uintptr_t)entry;
    uintptr_t span = (uintptr_t)sizeof(x1__imageMapper.typeLists);
    size_t index;
    uintptr_t first;

    if (ptr < base || ptr - base >= span) {
        return 0;
    }
    index = (size_t)((ptr - base) / sizeof(SvTypeList));
    first = (uintptr_t)x1__imageMapper.typeLists[index].entries;
    if (ptr >= first && ptr < first + sizeof(x1__imageMapper.typeLists[index].entries)) {
        return &x1__imageMapper.typeLists[index];
    }
    return 0;
}

/*
 * The resident pictures of a list's file. They are looked up once per registration, when a
 * session with render services is there, and stay until the list is cleared.
 */
static X1EffectImages *svListImages(SvTypeList *typeList) {
    const ZGameRunArgs *session;

    if (typeList->images != 0 || typeList->imagesTried || typeList->file == 0) {
        return typeList->images;
    }
    session = x1_frame_session();
    if (session == 0 || session->render == 0) {
        return 0;
    }
    typeList->imagesTried = 1;
    typeList->images = x1_effect_images_open_keyed(typeList->file, typeList->fileKey);
    return typeList->images;
}

ZrImage *x1_svGetImage(const SvTypeListEntry *image, const SvTypeListEntry *clut) {
    SvTypeList *typeList;
    X1EffectImages *listImages;
    ZrImage *result;

    if (image == 0 || clut == 0 || image->used == 0 || clut->used == 0) {
        return 0;
    }
    if (image->resourceKind != SV_RES_IMAGE || clut->resourceKind != SV_RES_CLUT) {
        return 0;
    }
    if (sSvGetImageMru.image == image && sSvGetImageMru.clut == clut &&
        sSvGetImageMru.imageBase == image->basePointer && sSvGetImageMru.clutBase == clut->basePointer &&
        sSvGetImageMru.result != 0) {
        return sSvGetImageMru.result;
    }
    typeList = svListOfEntry(image);
    if (typeList == 0 || svListOfEntry(clut) != typeList) {
        return 0;
    }
    listImages = svListImages(typeList);
    result = x1_effect_images_find(listImages, image->basePointer, clut->basePointer, 0, 0);
    if (result != 0) {
        sSvGetImageMru.image = image;
        sSvGetImageMru.clut = clut;
        sSvGetImageMru.images = listImages;
        sSvGetImageMru.imageBase = image->basePointer;
        sSvGetImageMru.clutBase = clut->basePointer;
        sSvGetImageMru.result = result;
    }
    return result;
}

/* Returns the first used entry of the type list whose type byte equals the low byte of flags, or 0. */
static void *svGetImageListItemSub(int type, unsigned int flags) {
    SvTypeList *typeList;
    SvTypeListEntry *entry;
    int index;

    typeList = svGetTypeList(type);
    entry = typeList->entries;
    index = 0;
    while (index < SV_ENTRY_COUNT) {
        if (entry->used != 0 && entry->type == (unsigned char)flags) {
            return entry;
        }
        entry++;
        index++;
    }
    return 0;
}

/*
 * Looks up an item by flags, choosing the type list from the flag bits: 0x100
 * uses list 0, 0x800 uses list 15, 0x200, 0x400 and 0x1000 use `type`, and any
 * other value uses list 14.
 */
void *x1_svGetImageListItem(int type, unsigned int flags) {
    int typeIndex;

    if ((flags & 0x100) != 0) {
        typeIndex = 0;
    } else if ((flags & 0x200) != 0) {
        typeIndex = type;
    } else if ((flags & 0x400) != 0) {
        typeIndex = type;
    } else if ((flags & 0x800) != 0) {
        typeIndex = 15;
    } else if ((flags & 0x1000) != 0) {
        typeIndex = type;
    } else {
        typeIndex = 14;
    }
    if (typeIndex < 0 || typeIndex >= SV_TYPE_LIST_COUNT) {
        return 0;
    }
    return svGetImageListItemSub(typeIndex, flags);
}

/* Returns the first used entry of list 0 whose name equals `name`, or 0. */
static SvTypeListEntry *svGetResFromName(const char *name) {
    SvTypeList *typeList;
    SvTypeListEntry *entry;
    int index;

    typeList = svGetTypeList(0);
    entry = typeList->entries;
    index = 0;
    while (index < SV_ENTRY_COUNT) {
        if (entry->used != 0 && strcmp(entry->name, name) == 0) {
            return entry;
        }
        entry++;
        index++;
    }
    return 0;
}

/*
 * The picture of the image and the palette named by `baseName` in the common list, and the
 * image's size in hundredths. Returns `parameter`, or 0 with it cleared when either is
 * missing. The image is null when the render pack has no picture of the pair.
 */
SvImageParameter *x1_svGetPrmFromName(const char *baseName, SvImageParameter *parameter) {
    char resourceName[128];
    SvTypeListEntry *bitmap;
    SvTypeListEntry *clut;

    snprintf(resourceName, sizeof(resourceName), x1_imageBmpNameFormat, baseName);
    bitmap = svGetResFromName(resourceName);
    snprintf(resourceName, sizeof(resourceName), x1_imageClutNameFormat, baseName);
    clut = svGetResFromName(resourceName);

    if (bitmap != 0 && clut != 0) {
        parameter->image = x1_svGetImage(bitmap, clut);
        parameter->width = bitmap->width * 0.01f;
        parameter->height = bitmap->height * 0.01f;
        return parameter;
    }
    memset(parameter, 0, sizeof(*parameter));
    return 0;
}

/*
 * Makes the pictures of the list resident before its particles are drawn, which is where the
 * original sent the list's images and palettes to texture memory. Returns the number of
 * image items.
 */
int x1_svLoadImageList(SvTypeList *typeList) {
    int textureCount = 0;
    int index;

    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used != 0 && typeList->entries[index].resourceKind == SV_RES_IMAGE) {
            textureCount++;
        }
    }
    if (textureCount > 0) {
        svListImages(typeList);
    }
    return textureCount;
}

/* Returns the index of the lowest set bit of value from bit 1 up, or 0 when there is none. */
static int svGetSizeBit(unsigned int value) {
    unsigned int mask;
    int bitIndex;

    mask = 2;
    bitIndex = 1;
    while (bitIndex < 32) {
        if ((value & mask) != 0) {
            return bitIndex;
        }
        mask <<= 1;
        bitIndex++;
    }
    return 0;
}

/*
 * Adds an image chunk as a list entry and gives it the place the list's running address has
 * reached, which then advances by the texture memory the chunk reserves. Returns the entry
 * index, or -1 when the list is full.
 */
static int svAddImage(SvTypeList *typeList, const X1EffectChunk *chunk) {
    int index;
    int storageSize;
    SvTypeListEntry *entry;

    index = svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }

    entry = &typeList->entries[index];
    entry->data = x1_effect_chunk_data(chunk);
    entry->used = 1;
    entry->resourceKind = SV_RES_IMAGE;
    entry->typeFlags = chunk->typeFlags;
    entry->width = chunk->width;
    entry->height = chunk->height;
    entry->bitsPerPixel = chunk->bitsPerPixel;
    entry->textureWidthExponent = svGetSizeBit(entry->width);
    entry->textureHeightExponent = svGetSizeBit(entry->height);
    entry->name = chunk->name;

    storageSize = chunk->storageSize;
    if (chunk->bitsPerPixel == 4) {
        entry->bufferWidthPixels = chunk->width >> 1;
        if (entry->height * 2 < entry->width) {
            storageSize *= entry->width / (entry->height * 2);
        }
    } else if ((unsigned int)entry->width < (unsigned int)entry->height) {
        entry->bufferWidthPixels = chunk->width * entry->height / entry->width;
    } else {
        entry->bufferWidthPixels = (unsigned short)chunk->width;
    }

    entry->basePointer = (unsigned short)((typeList->savedSize - (unsigned int)typeList->size) >> 6);
    typeList->savedSize += (unsigned int)storageSize >> 2;
    return index;
}

/* Adds a palette chunk as a list entry and advances the running address by 256 words (8 bits
 * per pixel) or 128. */
static int svAddClut(SvTypeList *typeList, const X1EffectChunk *chunk) {
    SvTypeListEntry *entry;
    int index;

    index = svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->data = x1_effect_chunk_data(chunk);
    entry->used = 1;
    entry->resourceKind = SV_RES_CLUT;
    entry->typeFlags = chunk->typeFlags;
    entry->width = chunk->width;
    entry->height = chunk->height;
    entry->bitsPerPixel = chunk->bitsPerPixel;
    entry->textureWidthExponent = svGetSizeBit(entry->width);
    entry->textureHeightExponent = svGetSizeBit(entry->height);
    entry->bufferWidthPixels = (unsigned short)(chunk->width * 4);
    entry->name = chunk->name;
    entry->basePointer = (unsigned short)((typeList->savedSize - (unsigned int)typeList->size) >> 6);
    typeList->savedSize += entry->bitsPerPixel == 8 ? 256 : 128;
    return index;
}

/* Adds a model chunk or the texture set of a model as a list entry. */
static int svAddModel(SvTypeList *typeList, const X1EffectChunk *chunk) {
    SvTypeListEntry *entry;
    int index;

    index = svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_MODEL;
    entry->name = chunk->name;
    entry->data = x1_effect_chunk_data(chunk);
    entry->typeFlags = chunk->typeFlags | 0x2000;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    /* The scene renderer draws the model, and the set that a model particle names, from
     * their twins. */
    x1_nml_twin_register_effect_chunk_keyed(typeList->file, typeList->fileKey,
                                            (size_t)((const char *)chunk - (const char *)typeList->file),
                                            chunk->kind == X1_EFFECT_CHUNK_MODEL, entry->data);
    return index;
}

/* Adds a script chunk as a list entry, laid out like svAddModel but without the 0x2000 type
 * flag. */
static int svAddScript(SvTypeList *typeList, const X1EffectChunk *chunk) {
    SvTypeListEntry *entry;
    int index;

    index = svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_SCRIPT;
    entry->name = chunk->name;
    entry->data = x1_effect_chunk_data(chunk);
    entry->typeFlags = chunk->typeFlags;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    return index;
}

/*
 * Adds an embedded effect file as a script entry: its script table, the chunk's name and
 * its type flags.
 */
static int svAddScript2(SvTypeList *typeList, const X1EffectChunk *chunk) {
    SvTypeListEntry *entry;
    int index;

    index = svImageListAlloc(typeList);
    if (index < 0) {
        return -1;
    }
    entry = &typeList->entries[index];
    entry->resourceKind = SV_RES_SCRIPT;
    entry->name = chunk->name;
    entry->data = x1_effect_chunk_script(chunk);
    entry->typeFlags = chunk->typeFlags;
    entry->used = 1;
    entry->height = 0;
    entry->width = 0;
    return index;
}

/*
 * Walks the chunks of a file and adds each one to the type list by its kind, until the end
 * chunk or an unknown kind. The file header and kind 2, which no file contains, are
 * stepped over. chunkFile is a list of addresses whose first entry is the file.
 */
static void svAnalyzeChunk(SvTypeList *typeList, void *chunkFile) {
    const void *file = ((void *const *)chunkFile)[0];
    const X1EffectChunk *chunk;

    typeList->file = file;
    typeList->fileKey = file != 0 ? x1_effect_file_key(file) : 0;
    typeList->images = 0;
    typeList->imagesTried = 0;
    svGetImageCacheReset();
    for (chunk = x1_effect_chunk_first(file, 0); chunk != 0 && chunk->kind != X1_EFFECT_CHUNK_END;
         chunk = x1_effect_chunk_next(file, 0, chunk)) {
        switch (chunk->kind) {
        case X1_EFFECT_CHUNK_IMAGE:
        case X1_EFFECT_CHUNK_PACK_IMAGE: svAddImage(typeList, chunk); break;
        case X1_EFFECT_CHUNK_CLUT: svAddClut(typeList, chunk); break;
        case X1_EFFECT_CHUNK_MODEL:
        case X1_EFFECT_CHUNK_TEXTURES: svAddModel(typeList, chunk); break;
        case X1_EFFECT_CHUNK_SCRIPT: svAddScript(typeList, chunk); break;
        case X1_EFFECT_CHUNK_EMBEDDED: svAddScript2(typeList, chunk); break;
        default: break;
        }
    }
}

/* Clears the image mapper. The running address of every list starts at the start of its
 * area. */
void x1_svInitImageMapper(void) {
    int index;

    for (index = 0; index < SV_TYPE_LIST_COUNT; index++) {
        x1_effect_images_close(x1__imageMapper.typeLists[index].images);
    }
    svGetImageCacheReset();
    memset(&x1__imageMapper, 0, sizeof(x1__imageMapper));
    for (index = 0; index < SV_TYPE_LIST_COUNT; index++) {
        x1__imageMapper.typeLists[index].size = 0;
        x1__imageMapper.typeLists[index].savedSize = 0;
        x1__imageMapper.typeLists[index].entryCount = 0;
        x1__imageMapper.typeLists[index].width = 0;
        x1__imageMapper.typeLists[index].height = 0;
    }
}

static void svInitRefImage(void) {
    SvImageMapperStorage *storage;
    int index;

    storage = &x1__imageMapper;
    for (index = 0; index < SV_TYPE_LIST_COUNT; index++) {
        storage->referenceImages[index].words[0] = 0;
        storage->referenceImages[index].words[1] = 0;
    }
}

/*
 * Adds a file to type list `type`. A list that already has entries is cleared
 * first, and `width` and `height` are stored in the list header.
 */
void x1_svAddImageMapper(int type, int width, void *chunk, int height) {
    SvTypeList *typeList;

    typeList = svGetTypeList(type);
    if (typeList->entryCount != 0) {
        x1_svImageListDestroy(typeList);
    }
    typeList->height = (short)height;
    typeList->width = (short)width;
    typeList->entryCount = (short)((u16)typeList->entryCount + 1);
    svAnalyzeChunk(typeList, chunk);
}

void x1_svDeleteImageMapper(int type) {
    SvTypeList *typeList = svGetTypeList(type);

    if (typeList->entryCount != 0) {
        x1_svImageListDestroy(typeList);
    }
}

/* Clears the first list among 2 to 13 whose width equals `id`. */
void x1_svDeleteImageMapperID(int id) {
    int index;

    for (index = 2; index < 14; index++) {
        if (x1__imageMapper.typeLists[index].width == id) {
            x1_svImageListDestroy(&x1__imageMapper.typeLists[index]);
            return;
        }
    }
}

/* Clears the first list among 2 to 13 whose height equals `data`. */
void x1_svDeleteImageMapperData(int data) {
    int index;

    for (index = 2; index < 14; index++) {
        if (x1__imageMapper.typeLists[index].height == data) {
            x1_svImageListDestroy(&x1__imageMapper.typeLists[index]);
            return;
        }
    }
}

/*
 * Loads effect `effectNo`: effect files go through srsFileLoadCf, battle images
 * into the battle image buffer. Returns the resource kind, or -1 when the load
 * is queued or fails.
 */
int x1_svFileLoadScript(int cfId, int effectNo) {
    int charNo;
    int effectType;
    SrsMemRes *resource;
    int result;
    int loadedSize;

    x1_srsAnalyzeEftNo(effectNo, &charNo, &effectType);
    if (effectType == SRS_RES_EFFECT) {
        return x1_srsFileLoadCf(cfId, effectNo);
    }
    result = -1;
    if (effectType == SRS_RES_BATTLE_IMAGE) {
        if (x1__srsMemRes.battleImage != 0) {
            int previousEffect = x1__srsMemRes.no[SRS_RES_BATTLE_IMAGE];
            if (effectNo == previousEffect) {
                return SRS_RES_BATTLE_IMAGE;
            }
            if (!x1_sefIsFinishEffect2(previousEffect)) {
                x1_sefGetLoadQue();
                x1_sefSetLoadQue(effectNo);
                return -1;
            }
            x1_svDeleteImageMapper(SRS_RES_BATTLE_IMAGE);
        }
        resource = &x1__srsMemRes;
        x1_sefSetLoadQue(0);
        if (resource->battleImage == 0) {
            resource->battleImage = x1_smAlloc(SV_BATTLE_IMAGE_SIZE);
            if (resource->battleImage == 0) {
                return -1;
            }
        }
        resource->no[SRS_RES_BATTLE_IMAGE] = effectNo;
        resource->pending[SRS_RES_BATTLE_IMAGE] = 1;
        loadedSize = x1_srsLoadEffectData(resource->battleImage, effectNo);
        if (loadedSize < 0) {
            resource->pending[SRS_RES_BATTLE_IMAGE] = 0;
            resource->no[SRS_RES_BATTLE_IMAGE] = 0;
            return -1;
        }
        return SRS_RES_BATTLE_IMAGE;
    }
    return result;
}

/*
 * Returns the script entry for `effectId`: list 14's first entry when it is in
 * use, otherwise the first script entry whose name starts with the effect's
 * resource name, or 0.
 */
SvTypeListEntry *x1_svGetScript(int effectId) {
    const char *resourceName = x1_srsGetEsdData(effectId);
    int mapperIndex;
    SvTypeList *typeList;
    int index;

    if (resourceName == 0) {
        return 0;
    }
    mapperIndex = x1_sefSearchMapperIndex(effectId);
    if (mapperIndex < 0 || mapperIndex >= SV_TYPE_LIST_COUNT) {
        return 0;
    }
    typeList = &x1__imageMapper.typeLists[mapperIndex];
    if (mapperIndex == 14) {
        if (typeList->entries[0].used != 0 && typeList->entries[0].resourceKind != 0) {
            return typeList->entries;
        }
    }
    for (index = 0; index < SV_ENTRY_COUNT; index++) {
        if (typeList->entries[index].used != 0 && typeList->entries[index].resourceKind == SV_RES_SCRIPT) {
            if (strncmp(resourceName, typeList->entries[index].name, strlen(resourceName)) == 0) {
                return &typeList->entries[index];
            }
        }
    }
    return 0;
}

/* ---- The packet functions ---- */

/* Draws the collected primitives into the frame being built, then empties the packet. */
void x1_SGsSendPacket(SGsPacket *packet) {
    if (packet->count != 0) {
        svPacketDraw(packet);
        packet->count = 0;
        packet->tagIndex = 0;
        packet->loopCount = 1;
        packet->open = 0;
        packet->primitiveCount = 0;
    }
}

void x1_SGsInitGifPacket(SGsPacket *packet) {
    packet->loopCount = 1;
    packet->base = svPacketVertices;
    packet->primitives = svPacketPrimitives;
    packet->primitiveCount = 0;
    packet->open = 0;
    packet->tagIndex = 0;
    packet->count = 0;
    svPacketViewUsed = 0;
}

/*
 * Sets the drawing environment of the effects and copies the studio's second light set into
 * the default light and its matrices into the default light matrices. The upper-left 3x3
 * of _defMatLc is cleared. The environment: the depth test passes for nearer or equal
 * depths and the depth is not written, pixels of alpha 0 are not drawn, textures are
 * filtered and clamped and modulate the vertex color with their alpha.
 */
void x1_SGsInitEnv(void) {
    SGsPacket *packet = &x1__packet;
    StudioLight *light;
    int row;
    int column;
    float *rowStart;

    zr_state_default(&svEnvironment);
    svEnvironment.depth_test = ZR_DEPTH_GEQUAL;
    svEnvironment.depth_write = 0;
    svEnvironment.alpha_test = ZR_ATEST_GREATER;
    svEnvironment.alpha_ref = 0;
    svEnvironment.alpha_fail = ZR_AFAIL_KEEP;
    svEnvironment.filter_linear = 1;
    svEnvironment.clamp_u = 1;
    svEnvironment.clamp_v = 1;
    svEnvironment.texture_function = ZR_TFX_MODULATE;
    svEnvironment.texture_alpha = 1;
    svEnvironmentSet = 1;
    svSetCameraScissor(x1_xglStudioGetActiveCamera());
    x1_SGsInitGifPacket(packet);
    packet->image = 0;
    packet->imageWidth = 0;
    packet->imageHeight = 0;
    packet->blend = ZR_BLEND_NORMAL;
    packet->fixedAlpha = 0x80;
    packet->clampS = 1;
    packet->clampT = 1;

    light = x1_xglStudioGetLight2();
    if (light == 0) {
        return;
    }
    _Static_assert(sizeof(StudioLight) == sizeof(x1__defLight), "the default light is a studio light set");
    memcpy(x1__defLight, light, sizeof(x1__defLight));

    x1_xglLightCalcMatrix(light);
    QuadwordCopyMatrixT0(&x1__defMatLcMod, &light->color_modifier_matrix);
    QuadwordCopyMatrixT0(&x1__defMatLc, &light->color_modifier_matrix);
    QuadwordCopyMatrixT0(&x1__defMatLn, &light->normal_matrix);

    rowStart = x1__defMatLc[0];
    for (row = 0; row < 3; row++) {
        for (column = 2; column >= 0; column--) {
            rowStart[column] = 0.0f;
        }
        rowStart += 4;
    }
}

/* The depth test of the primitives opened from now on: nearer or equal depths pass, or every
 * depth. The packet is emptied. */
void x1_SGsSetZTestEnv(int enable) {
    if (!svEnvironmentSet) {
        x1_SGsInitEnv();
    }
    x1_SGsInitGifPacket(&x1__packet);
    svEnvironment.depth_test = enable != 0 ? ZR_DEPTH_GEQUAL : ZR_DEPTH_ALWAYS;
}

/* Empties the packet, then sets the model library's light matrices from the default ones.
 * The original also gave the graphics chip back the depth writes and the texture filter of
 * the models, which the port's states carry with each draw. */
void x1_SGsRestoreEnv(void) {
    x1_SGsInitGifPacket(&x1__packet);
    x1_nmlModelSetLight(&x1__defMatLcMod, &x1__defMatLn);
}

/*
 * Opens a primitive of kind and flags `prim` whose vertices are given the `nreg` values of
 * the list `registers`. SGsCloseGifPacket ends it.
 */
void x1_SGsOpenGifPacket(SGsPacket *packet, int prim, unsigned long long registers, unsigned int nreg) {
    SGsPrimitive *primitive;

    if (packet->base == 0) {
        x1_SGsInitGifPacket(packet);
    }
    if (packet->open) {
        x1_SGsCloseGifPacket(packet);
    }
    if (packet->primitiveCount >= SGS_PRIMITIVE_CAPACITY) {
        svPacketMakeRoom(packet);
    }
    primitive = &packet->primitives[packet->primitiveCount];
    svPacketState(packet, prim, &primitive->state);
    primitive->prim = prim;
    primitive->world = SGS_SCREEN;
    primitive->effectFlags = 0;
    primitive->scissorFullWidth = (unsigned char)(!svScissorEnable || svScissorFullWidth);
    primitive->wide2dStretch = (unsigned char)svWide2dStretch;
    packet->loopCount = 1;
    packet->tagIndex = packet->count;
    packet->prim = prim;
    packet->registers = registers;
    packet->registerCount = (int)(nreg & 0xF);
    packet->registerIndex = 0;
    packet->open = 1;
    memset(&packet->pending, 0, sizeof(packet->pending));
    packet->pending.rgba = 0x80808080u;
    packet->pending.q = 1.0f;
    packet->pending.fog = 255;
}

void x1_SGsCloseGifPacket(SGsPacket *packet) {
    SGsPrimitive *primitive;
    int count;

    if (!packet->open) {
        return;
    }
    packet->open = 0;
    count = packet->count - packet->tagIndex;
    packet->loopCount = count;
    if (count <= 0) {
        return;
    }
    primitive = &packet->primitives[packet->primitiveCount++];
    primitive->first = packet->tagIndex;
    primitive->count = count;
}

void x1_SGsSetWorldCamera(SGsPacket *packet, const StudioCamera *camera, const Matrix4 clip, const Vector4 *scale,
                          const Vector4 *offset) {
    ZrViewParams view;
    int lane;

    memset(&view, 0, sizeof(view));
    memcpy(view.clip_matrix, clip, sizeof(view.clip_matrix));
    x1_xglCameraViewParams(camera, x1_xglStudioCameraId(camera), &view);
    for (lane = 0; lane < 3; lane++) {
        view.screen_scale[lane] = (&scale->x)[lane];
        view.screen_offset[lane] = (&offset->x)[lane];
    }
    /* The origin of the original picture: the points come out in its coordinates, as the
     * positions of the other primitives are, and both are placed in the middle of a wider one. */
    view.draw_origin[0] = (float)(SGS_ORIGIN_X / 16);
    view.draw_origin[1] = (float)(SGS_ORIGIN_Y / 16);
    if (svPacketViewUsed && memcmp(&view, &svPacketView, sizeof(view)) != 0) {
        /* The world primitives collected keep the camera they were collected with. */
        if (packet->open)
            x1_SGsCloseGifPacket(packet);
        svPacketMakeRoom(packet);
    }
    svPacketView = view;
    svSetCameraScissor(camera);
}

void x1_SGsOpenWorldPacket(SGsPacket *packet, int prim, unsigned int effectFlags, const Matrix4 *place) {
    SGsPrimitive *primitive;

    x1_SGsOpenGifPacket(packet, prim, 0, 0);
    primitive = &packet->primitives[packet->primitiveCount];
    primitive->effectFlags = effectFlags;
    if (place != 0) {
        primitive->world = SGS_WORLD_QUAD;
        memcpy(svPacketPlaces[packet->primitiveCount], place, sizeof(svPacketPlaces[0]));
    } else {
        primitive->world = SGS_WORLD_STRIP;
        if ((prim & SGS_PRIM_KIND) == SGS_PRIM_LINES || (prim & SGS_PRIM_KIND) == SGS_PRIM_LINE_STRIP)
            primitive->effectFlags |= ZR_EFFECT_LINES;
    }
    svPacketViewUsed = 1;
}

void x1_SGsAddWorldVertex(SGsPacket *packet, const Vector4 *point, float s, float t, unsigned int rgba) {
    ZrEffectVertex vertex;

    zgs_vec_store(vertex.position, zgs_vec_load(point));
    vertex.s = s;
    vertex.t = t;
    vertex.rgba = rgba;
    svPacketAddPoint(packet, &vertex);
}

unsigned int x1_SGsPackRgba(const unsigned int words[4]) {
    return svPacketRgba(words);
}

void x1_SGsSetImage(SGsPacket *packet, ZrImage *image) {
    packet->image = image;
    packet->imageWidth = 0;
    packet->imageHeight = 0;
    if (image != 0) {
        zr_image_size(image, &packet->imageWidth, &packet->imageHeight);
    }
}

void x1_SGsSetBlend(SGsPacket *packet, int blend, int fixedAlpha) {
    packet->blend = (unsigned char)blend;
    packet->fixedAlpha = (unsigned char)fixedAlpha;
}

void x1_SGsSetClamp(SGsPacket *packet, int clampS, int clampT) {
    packet->clampS = clampS != 0;
    packet->clampT = clampT != 0;
}

/* The color of the next vertices: red, green, blue and alpha in the low byte of each word. */
void x1_SGsAddGifRGBA(SGsPacket *packet, Quadword rgba) {
    unsigned int words[4];

    memcpy(words, &rgba, sizeof(words));
    svPacketNextRegister(packet);
    packet->pending.rgba = svPacketRgba(words);
}

/*
 * Adds a vertex at a screen position in pixels, which the original stored in sixteenths of
 * a pixel offset by SGS_ORIGIN_X and SGS_ORIGIN_Y. z and fog are stored unchanged.
 */
void x1_SGsAddGifXYZ2(SGsPacket *packet, int x, int y, int z, int fog) {
    if (!packet->open) {
        return;
    }
    svPacketNextRegister(packet);
    svPacketAddPosition(packet, (unsigned int)(x * 0x10 + SGS_ORIGIN_X), (unsigned int)(y * 0x10 + SGS_ORIGIN_Y),
                        (unsigned int)z, fog > 255 ? 255 : (fog < 0 ? 0 : fog));
}

/* Four words that are the value of the list that comes next: a color, a texture position or
 * a position, as the list of the open primitive says. */
void x1_SGsAddGifData(SGsPacket *packet, Quadword data) {
    unsigned int words[4];

    memcpy(words, &data, sizeof(words));
    svPacketWrite(packet, words);
}

/* The texture position of the next vertices, s and t multiplied by q. */
void x1_SGsAddGifSTQ(SGsPacket *packet, float texture_s, float texture_t, float texture_q) {
    svPacketNextRegister(packet);
    packet->pending.s = texture_s;
    packet->pending.t = texture_t;
    packet->pending.q = texture_q;
}

/* The texture position of the next vertices in texels of the packet's image. */
void x1_SGsAddGifUV(SGsPacket *packet, int u_coordinate, int v_coordinate) {
    svPacketNextRegister(packet);
    svPacketSetUV(packet, (unsigned int)u_coordinate << 4, (unsigned int)v_coordinate << 4);
}

/* ---- The drawing of particles ---- */

/*
 * The state of the particle drawer. The original kept it in the registers of the vector
 * unit between the calls: x1_sefDrawSchedulerEffect sets the camera's view matrix and screen
 * scale and offset for one scheduler slot, and each particle list sets the inverse view and
 * the rotation of its particles before it draws them.
 */
typedef struct SvParticleDrawer {
    const StudioCamera *camera; /* the active camera */
    Matrix4 view;               /* the view matrix of the active camera */
    Vector4 screenScale;        /* screen position = screenOffset + projected position * screenScale */
    Vector4 screenOffset;
    Matrix4 inverseView; /* x1__invView: the frame of the sprites that face the camera */
    Vector4 rotation[3]; /* the rotation rows the particles are placed with */
} SvParticleDrawer;

static SvParticleDrawer svDrawer;

/* The camera of one scheduler slot. */
static void svDrawerSetCamera(SvParticleDrawer *drawer, const StudioCamera *camera) {
    drawer->camera = camera;
    zgs_vec_copy_matrix(drawer->view, camera->viewMatrix);
    drawer->screenScale = camera->screenScale;
    drawer->screenOffset = camera->screenOffset;
    svSetCameraScissor(camera);
}

/* The inverse view and the rotation of the particles of one list. */
static void svDrawerSetFrame(SvParticleDrawer *drawer, const Matrix4 inverseView, const float rotation[4][4]) {
    int row;

    zgs_vec_copy_matrix(drawer->inverseView, inverseView);
    for (row = 0; row < 3; row++) {
        drawer->rotation[row] = zgs_vec_load(rotation[row]);
    }
}

/* True when the distance of the sphere to one of three planes, the lanes x, y and z of the
 * plane matrix applied to its centre, is not below its radius. */
static int svOutsidePlanes(const Matrix4 planes, Vector4 center, float radius) {
    Vector4 distance = zgs_vec_apply_point(planes, center);
    float distances[3] = {distance.x, distance.y, distance.z};
    int plane;

    for (plane = 0; plane < 3; plane++) {
        if (!(distances[plane] < radius)) {
            return 1;
        }
    }
    return 0;
}

/*
 * The clip test of a sphere: the point in x, y and z of `scheduler`, the radius in w. The
 * six planes are the rows of the two clip matrices of the camera, those of the second
 * first. Returns 1 when the sphere is not inside one of the planes, 0 when it is inside all.
 */
static int x1_sefClipViewVolumeA(void *scheduler, const Matrix4 clip[2]) {
    Vector4 sphere = zgs_vec_load(scheduler);
    float radius = 0.0f + sphere.w;

    if (svOutsidePlanes(clip[1], sphere, radius)) {
        return 1;
    }
    return svOutsidePlanes(clip[0], sphere, radius);
}

/*
 * Returns sefClipViewVolumeA's result for `scheduler` with the clip matrices of the camera
 * `effect`.
 */
int x1_sefClipViewVolume(void *scheduler, void *effect) {
    return x1_sefClipViewVolumeA(scheduler, ((StudioCamera *)effect)->clipMatrices);
}

/* The rows of source through the drawer's rotation with translation as the fourth row:
 * row i = rotation[0] * source[i].x + rotation[1] * y + rotation[2] * z + translation * w. */
static void svPlaceRows(Matrix4 destination, const SvParticleDrawer *drawer, Vector4 translation,
                        const Matrix4 source) {
    Matrix4 placement;
    int row;

    for (row = 0; row < 3; row++) {
        zgs_vec_set_row(placement, row, drawer->rotation[row]);
    }
    zgs_vec_set_row(placement, 3, translation);
    zgs_vec_mul_matrix(destination, placement, source);
}

/* Scales the four rows by the four lanes of scale. */
static void svScaleRows(Matrix4 rows, Vector4 scale) {
    zgs_vec_set_row(rows, 0, zgs_vec_scale(zgs_vec_row(rows, 0), scale.x));
    zgs_vec_set_row(rows, 1, zgs_vec_scale(zgs_vec_row(rows, 1), scale.y));
    zgs_vec_set_row(rows, 2, zgs_vec_scale(zgs_vec_row(rows, 2), scale.z));
    zgs_vec_set_row(rows, 3, zgs_vec_scale(zgs_vec_row(rows, 3), scale.w));
}

static unsigned int svParticleColor(const SefParticle *particle) {
    return ((unsigned int)particle->color[0] & 0xFFu) | ((unsigned int)particle->color[1] & 0xFFu) << 8 |
           ((unsigned int)particle->color[2] & 0xFFu) << 16 | ((unsigned int)particle->color[3] & 0xFFu) << 24;
}

/* The picture of a sprite particle: its image read through its palette. */
static ZrImage *svParticleImage(const SefParticle *particle) {
    return x1_svGetImage((const SvTypeListEntry *)particle->anim.image, (const SvTypeListEntry *)particle->anim.palette);
}

/* Opens the strip of a sprite particle with its picture and blend. */
static void svBeginParticle(SGsPacket *packet, ZrImage *image, const SefParticle *particle) {
    const SvParticleBlend *blend = &alphaTbl_004CBE78[particle->blend & 3];

    x1_SGsSetImage(packet, image);
    x1_SGsSetBlend(packet, blend->blend, blend->fixedAlpha);
    x1_SGsOpenGifPacket(packet, SV_PARTICLE_PRIM, 0, 0);
}

/*
 * Adds a sprite particle in the world: its four corners in the space of rows, which places them
 * in the world, with the texture positions of the context and the particle's color. The render
 * services project it with the drawer's camera when the packet is drawn and leave it out when a
 * corner lies outside the clip volume (zr_effect_quad).
 */
static void svAddWorldParticle(SGsPacket *packet, const SvParticleDrawer *drawer, ZrImage *image,
                               const SefParticle *particle, const Matrix4 rows, const Vector4 corners[4],
                               const SvTexturePosition *textureCoordinates, unsigned int effectFlags) {
    const SvParticleBlend *blend = &alphaTbl_004CBE78[particle->blend & 3];
    unsigned int rgba = svParticleColor(particle);
    int i;

    x1_SGsSetWorldCamera(packet, drawer->camera, drawer->view, &drawer->screenScale, &drawer->screenOffset);
    x1_SGsSetImage(packet, image);
    x1_SGsSetBlend(packet, blend->blend, blend->fixedAlpha);
    x1_SGsOpenWorldPacket(packet, SV_PARTICLE_PRIM, effectFlags, (const Matrix4 *)rows);
    for (i = 0; i < 4; i++) {
        x1_SGsAddWorldVertex(packet, &corners[i], textureCoordinates[i].s, textureCoordinates[i].t, rgba);
    }
    x1_SGsCloseGifPacket(packet);
}

/*
 * A vertex of a screen space sprite: the texture position, then the screen position, which
 * the original truncated to whole pixels.
 */
static void svAppendSpriteVertex(SGsPacket *packet, const SvTexturePosition *textureCoordinate,
                                 const SvSpriteVertex *vertex, float centerX, float centerY, unsigned int rgba) {
    Zr2dVertex out;

    memset(&out, 0, sizeof(out));
    out.x = (int)(centerX + vertex->x) * 16;
    out.y = (int)(centerY + vertex->y) * 16;
    out.z = SV_PARTICLE_2D_DEPTH;
    out.rgba = rgba;
    out.s = textureCoordinate->s;
    out.t = textureCoordinate->t;
    out.q = 1.0f;
    out.fog = 255;
    svPacketAddVertex(packet, &out);
}

static inline float svSpriteExtentPixels(float extent, float scale) {
    float scaledExtent = extent * scale;
    return scaledExtent * 100.0f;
}

/*
 * Adds a screen space sprite for the particle: four corners rotated by its angle and
 * offset from its position, which is in tenths of a pixel from the centre of the screen.
 */
void x1_sefDrawParticle2D(SefParticle *particle, SGsPacket *packet, const SvTexturePosition textureCoordinates[4]) {
    float scaleX;
    float scaleY;
    float halfWidth;
    float halfHeight;
    float centerX;
    float centerY;
    float offsetX;
    float offsetY;
    float angle;
    float sine;
    float cosine;
    float cornerX;
    float cornerY;
    SvSpriteVertex vertex;
    ZrImage *image;
    unsigned int rgba;
    const Vector4 *plane = &particle->sizeTrack.vector.floats;

    image = svParticleImage(particle);
    if (image == 0) {
        return;
    }
    rgba = svParticleColor(particle);
    svBeginParticle(packet, image, particle);

    scaleX = particle->scale.x;
    scaleY = particle->scale.y;
    halfWidth = particle->anim.halfWidth * scaleX;
    halfHeight = svSpriteExtentPixels(particle->anim.halfHeight, scaleY);
    centerX = particle->position.x * 10.0f;
    centerY = particle->position.y * 10.0f;
    offsetX = plane->x;
    offsetY = plane->y;
    centerX += SV_SCREEN_CENTER_X;
    centerY += SV_SCREEN_CENTER_Y;
    offsetX *= scaleX;
    offsetY *= scaleY;
    halfWidth *= 100.0f;
    angle = particle->rotationSum.z;
    sine = zgs_vec_sin(angle);
    cosine = zgs_vec_cos(angle);

    cornerX = offsetX - halfWidth;
    cornerY = offsetY - halfHeight;
    vertex.x = cornerX * cosine - cornerY * sine;
    vertex.y = cornerX * sine + cornerY * cosine;
    svAppendSpriteVertex(packet, &textureCoordinates[0], &vertex, centerX, centerY, rgba);
    cornerX = offsetX + halfWidth;
    cornerY = offsetY - halfHeight;
    vertex.x = cornerX * cosine - cornerY * sine;
    vertex.y = cornerX * sine + cornerY * cosine;
    svAppendSpriteVertex(packet, &textureCoordinates[1], &vertex, centerX, centerY, rgba);
    cornerX = offsetX - halfWidth;
    cornerY = offsetY + halfHeight;
    vertex.x = cornerX * cosine - cornerY * sine;
    vertex.y = cornerX * sine + cornerY * cosine;
    svAppendSpriteVertex(packet, &textureCoordinates[2], &vertex, centerX, centerY, rgba);
    cornerX = offsetX + halfWidth;
    cornerY = offsetY + halfHeight;
    vertex.x = cornerX * cosine - cornerY * sine;
    vertex.y = cornerX * sine + cornerY * cosine;
    svAppendSpriteVertex(packet, &textureCoordinates[3], &vertex, centerX, centerY, rgba);
    x1_SGsCloseGifPacket(packet);
}

/*
 * The placement of a model particle: its orientation rows through the drawer's rotation
 * with its position as translation, each row scaled by a lane of its scale.
 */
static void svRotMatrixScale(Matrix4 *dst, const SvParticleDrawer *drawer, const SefParticle *particle) {
    Matrix4 rows;

    svPlaceRows(rows, drawer, zgs_vec_load(&particle->position), particle->localMatrix);
    svScaleRows(rows, zgs_vec_load(&particle->scale));
    zgs_vec_copy_matrix(*dst, rows);
}

static inline unsigned long long svPackModelAlpha(unsigned char blendMode, int alphaValue) {
    unsigned long long alphaHigh = (unsigned long long)alphaValue << 32;
    return alphaTbl_2[blendMode & 3] | alphaHigh;
}

/*
 * Draws a model particle: copies the light matrix for its blend mode, writes its color
 * (128 is 1.0) into the last row with its alpha, and sets alpha, texture and place before
 * entering the model.
 */
void x1_svDrawModel(SefParticle *item, void *place) {
    Matrix4 lightMatrix;
    Matrix4 *sourceLight;
    unsigned long long alpha;
    const SvTypeListEntry *model = (const SvTypeListEntry *)item->anim.image;
    const SvTypeListEntry *textures = (const SvTypeListEntry *)item->anim.palette;

    if (model == 0) {
        return;
    }
    if (item->blend == 0 && item->color[3] == 128) {
        alpha = 0;
    } else {
        alpha = svPackModelAlpha(item->blend, item->color[3]);
        x1_nmlModelSetSortOffset(-5.0f);
    }
    x1_nmlModelSetFogCancel();
    sourceLight = item->blend == 0 ? &x1__defMatLcMod : &x1__defMatLc;
    QuadwordCopyMatrixT0(&lightMatrix, sourceLight);
    /* The color as floats times 1/128 on x, y and z, and the alpha as a float on w. */
    lightMatrix[3][0] = zgs_vec_from_fixed(item->color[0], 0) * 0.0078125f;
    lightMatrix[3][1] = zgs_vec_from_fixed(item->color[1], 0) * 0.0078125f;
    lightMatrix[3][2] = zgs_vec_from_fixed(item->color[2], 0) * 0.0078125f;
    lightMatrix[3][3] = zgs_vec_from_fixed(item->color[3], 0);
    x1_nmlModelSetLight(&lightMatrix, &x1__defMatLn);
    x1_nmlModelSetSpecularOff(1);
    if (item->anim.firstFlag & 1) {
        x1_nmlModelSetRenderStatus(256);
    }
    if (alpha != 0) {
        x1_nmlModelSetToumei(1);
        x1_nmlModelSetAlpha(alpha);
    }
    if (textures != 0 && textures->data != 0) {
        x1_nmlModelSetTexture((const char *)textures->data);
    }
    x1_nmlModelSetClip(1);
    x1_nmlModelSetPlace((Matrix4 *)place);
    X1_KEY_OWNER(X1_KEY_EFFECT_PARTICLE, (int)(item - (SefParticle *)x1_sevGetPtAllocator2(0)));
    x1_nmlModelEntryEffect(model->data);
    X1_KEY_OWNER_END();
}

/*
 * Adds a particle that lies in a plane of its own orientation (drawVariant 1 the xy plane, 2
 * the xz plane, 4 the yz plane), with perspective texture positions. The particle is left out
 * when a corner lies outside the clip volume.
 */
void x1_sefDrawParticle2(SefParticle *particle, const Vector4 *position, SGsPacket *packet,
                         SvParticleDrawContext *context) {
    const SvParticleDrawer *drawer = &svDrawer;
    const Vector4 *plane = &particle->sizeTrack.vector.floats;
    float halfWidth = particle->anim.halfWidth;
    float halfHeight = particle->anim.halfHeight;
    Matrix4 rows;
    Vector4 corners[4];
    ZrImage *image;
    int drawVariant;

    /* The particle's orientation placed at its position and scaled. */
    svPlaceRows(rows, drawer, *position, particle->localMatrix);
    svScaleRows(rows, *context->scale);

    drawVariant = context->drawVariant;
    if (drawVariant & 1) {
        zgs_vec_quad_corners(corners, *plane, halfWidth, halfHeight, 0, 1);
    } else if (drawVariant & 2) {
        zgs_vec_quad_corners(corners, *plane, halfWidth, halfHeight, 0, 2);
    } else if (drawVariant & 4) {
        zgs_vec_quad_corners(corners, *plane, halfWidth, halfHeight, 1, 2);
    } else {
        return;
    }
    image = svParticleImage(particle);
    if (image == 0) {
        return;
    }
    svAddWorldParticle(packet, drawer, image, particle, rows, corners, context->textureCoordinates, 0);
}

/*
 * Adds a particle that faces the camera, turned by its angle, with the texture positions as
 * they are: its corners are divided by the w of the first one, so that it lies flat on the
 * screen. The particle is left out when a corner lies outside the clip volume.
 */
void x1_sefDrawParticle(SefParticle *particle, const Vector4 *position, SGsPacket *packet,
                        SvParticleDrawContext *context) {
    const SvParticleDrawer *drawer = &svDrawer;
    float angle = particle->rotationSum.z;
    float cosine;
    float sine;
    Vector4 scale;
    Vector4 first;
    Vector4 second;
    Matrix4 rows;
    Vector4 corners[4];
    ZrImage *image;

    /* The rows of the inverse view through the rotation, with the position as translation. */
    svPlaceRows(rows, drawer, *position, drawer->inverseView);
    /* Turn the first two rows by the angle and scale the four rows. */
    cosine = 0.0f + zgs_vec_cos(angle);
    sine = 0.0f + zgs_vec_sin(angle);
    scale = *context->scale;
    first = zgs_vec_add(zgs_vec_scale(zgs_vec_row(rows, 0), cosine), zgs_vec_scale(zgs_vec_row(rows, 1), sine));
    second = zgs_vec_sub(zgs_vec_scale(zgs_vec_row(rows, 1), cosine), zgs_vec_scale(zgs_vec_row(rows, 0), sine));
    zgs_vec_set_row(rows, 0, zgs_vec_scale(first, scale.x));
    zgs_vec_set_row(rows, 1, zgs_vec_scale(second, scale.y));
    zgs_vec_set_row(rows, 2, zgs_vec_scale(zgs_vec_row(rows, 2), scale.z));
    zgs_vec_set_row(rows, 3, zgs_vec_scale(zgs_vec_row(rows, 3), scale.w));

    zgs_vec_quad_corners(corners, particle->sizeTrack.vector.floats, particle->anim.halfWidth, particle->anim.halfHeight,
                        0, 1);
    image = svParticleImage(particle);
    if (image == 0) {
        return;
    }
    svAddWorldParticle(packet, drawer, image, particle, rows, corners, context->textureCoordinates, ZR_EFFECT_FACING);
}

/* True for a line whose particles are drawn in screen space by the 2D pass. */
static int svLineIs2D(const SefLineData *line) {
    return (line->global.position != 0 && line->global.position->head[0] == SV_POINT_SCREEN) ||
           (line->global.direction != 0 && line->global.direction->head[0] == SV_POINT_SCREEN);
}

/* The word before the line's rotation track, which picks the plane of its sprites. */
static int svLineDrawVariant(const SefLineData *line) {
    if (line->rotationKeys == 0) {
        return 0;
    }
    return ((const short *)line->rotationKeys)[-1];
}

/*
 * Draws the particles of one effect line. Mode 1 draws only 2D effects as screen space
 * sprites. Other modes draw 3D sprites (mode 0) or models (mode 2), and count 2D effects
 * instead of drawing them.
 */
void x1_sefDrawParticleList(SefLineData *effect) {
    Matrix4 modelPlace;
    SvParticleDrawContext context;
    SGsPacket *packet;
    int is2D;
    int drawMode;
    SefParticle *particles;
    int available;
    int remaining;

    memset(&context, 0, sizeof(context));
    drawMode = _draw3D;
    is2D = svLineIs2D(effect);
    packet = &x1__packet;
    particles = x1_sevGetPtAllocator2(0);
    if (drawMode == 1 && is2D == 0) {
        return;
    }
    if (drawMode != 1 && is2D == 1) {
        _nEffect2D++;
        x1__imageMapper.referenceImages[_nowImage].words[1]++;
        return;
    }
    if (drawMode == 0) {
        x1__imageMapper.referenceImages[_nowImage].words[0]++;
    }
    context.textureCoordinates = stqTbl_004CBEA0;
    context.drawVariant = svLineDrawVariant(effect);
    svDrawerSetFrame(&svDrawer, x1__invView, _svUnitMatrix);
    x1_SGsInitGifPacket(packet);
    available = SV_PARTICLE_BATCH;
    for (remaining = 0; remaining < SEF_LINE_PARTICLE_COUNT; remaining++) {
        int index = effect->particles[remaining];
        SefParticle *item;

        if (index < 0) {
            continue;
        }
        item = &particles[index];
        if (item->color[3] == 0) {
            continue;
        }
        switch (drawMode) {
        case 2:
            if (item->anim.renderType == SV_RENDER_MODEL) {
                svRotMatrixScale(&modelPlace, &svDrawer, item);
                x1_svDrawModel(item, &modelPlace);
            }
            break;
        case 1:
            if (item->anim.renderType == SV_RENDER_SPRITE) {
                available--;
                x1_sefDrawParticle2D(item, packet, context.textureCoordinates);
                if (available == 0) {
                    available = SV_PARTICLE_BATCH;
                    x1_SGsSendPacket(packet);
                }
            }
            break;
        case 0:
            if (item->anim.renderType == SV_RENDER_SPRITE) {
                context.scale = &item->scale;
                if (context.drawVariant == 0) {
                    x1_sefDrawParticle(item, &item->position, packet, &context);
                } else {
                    x1_sefDrawParticle2(item, &item->position, packet, &context);
                }
                available--;
                if (available == 0) {
                    available = SV_PARTICLE_BATCH;
                    x1_SGsSendPacket(packet);
                }
            }
            break;
        }
    }
    x1_SGsSendPacket(packet);
}

/*
 * Draws the particles of one effect line with the scheduler's transform. Model
 * items are drawn in mode 2, sprites are projected in the other modes. Each particle is
 * placed with the scheduler matrix when the line or the scheduler flags ask for it.
 */
void x1_sefDrawParticleListCf(SefLineData *effect, SvParticleListCfContext *context, SchedulerState *scheduler) {
    Vector4 position;
    Vector4 scaledScale;
    Matrix4 modelPlace;
    Matrix4 particlePlace;
    int drawMode;
    SGsPacket *drawPacket;
    SefParticle *particles;
    int composePlace;
    int available;
    int remaining;

    drawMode = _draw3D;
    drawPacket = &x1__packet;
    particles = x1_sevGetPtAllocator2(0);
    composePlace = (effect->line_flags & 0x400) != 0 || (scheduler->flags & 0x1000) != 0;
    /* The particles of the list face the camera through the inverse view, unrotated. */
    svDrawerSetFrame(&svDrawer, x1__invView, _svUnitMatrix);
    x1_SGsInitGifPacket(drawPacket);
    available = SV_PARTICLE_BATCH;
    position.w = 1.0f;
    context->draw.drawVariant = svLineDrawVariant(effect);
    scaledScale.w = 1.0f;
    context->draw.scale = &scaledScale;
    for (remaining = 0; remaining < SEF_LINE_PARTICLE_COUNT; remaining++) {
        int index = effect->particles[remaining];
        SefParticle *item;

        if (index < 0) {
            continue;
        }
        item = &particles[index];
        if (composePlace != 0) {
            x1_MMathMulMatrix(&particlePlace, &item->parentMatrix, &scheduler->localMatrix);
            context->draw.place = &particlePlace;
            context->draw.scaleMultiplier = item->parentScale * scheduler->scale.x;
        }
        switch (drawMode) {
        case 2:
            if (item->anim.renderType == SV_RENDER_MODEL) {
                x1_MMathTranslateMatrix(&modelPlace, context->draw.place, &item->position);
                x1_MMathMulMatrix(&modelPlace, &modelPlace, &item->localMatrix);
                x1_MMathScaleMatrix(&modelPlace, &modelPlace, &item->scale);
                x1_svDrawModel(item, &modelPlace);
            }
            break;
        default:
            if (item->color[3] != 0 && item->anim.renderType == SV_RENDER_SPRITE) {
                x1_MMathApplyMatrix(&position, context->draw.place, &item->position);
                scaledScale = zgs_vec_scale_xyz(zgs_vec_load(&item->scale), context->draw.scaleMultiplier);
                if (context->draw.drawVariant == 0) {
                    x1_sefDrawParticle(item, &position, drawPacket, &context->draw);
                } else {
                    x1_sefDrawParticle2(item, &position, drawPacket, &context->draw);
                }
                available--;
            }
            break;
        }
        if (available == 0) {
            available = SV_PARTICLE_BATCH;
            x1_SGsSendPacket(drawPacket);
        }
    }
    x1_SGsSendPacket(drawPacket);
}

/* Computes the horizontal screen bounds (in 4:3 pixels) of one 2D sprite particle. Returns 0 when
 * any corner is non-finite or the sprite lies completely outside the 4:3 screen. */
static int svParticle2dXBounds(const SefParticle *particle, float *minX, float *maxX) {
    const Vector4 *plane = &particle->sizeTrack.vector.floats;
    float scaleX = particle->scale.x;
    float scaleY = particle->scale.y;
    float halfWidth = particle->anim.halfWidth * scaleX * 100.0f;
    float halfHeight = svSpriteExtentPixels(particle->anim.halfHeight, scaleY);
    float centerX = particle->position.x * 10.0f + SV_SCREEN_CENTER_X;
    float centerY = particle->position.y * 10.0f + SV_SCREEN_CENTER_Y;
    float offsetX = plane->x * scaleX;
    float offsetY = plane->y * scaleY;
    float angle = particle->rotationSum.z;
    float sine = zgs_vec_sin(angle);
    float cosine = zgs_vec_cos(angle);
    const float dx[4] = {offsetX - halfWidth, offsetX + halfWidth, offsetX - halfWidth, offsetX + halfWidth};
    const float dy[4] = {offsetY - halfHeight, offsetY - halfHeight, offsetY + halfHeight, offsetY + halfHeight};
    float loX = 1.0e9f;
    float hiX = -1.0e9f;
    float loY = 1.0e9f;
    float hiY = -1.0e9f;
    int c;

    for (c = 0; c < 4; c++) {
        float sx = centerX + dx[c] * cosine - dy[c] * sine;
        float sy = centerY + dx[c] * sine + dy[c] * cosine;

        if (!(sx >= -32768.0f && sx <= 32768.0f && sy >= -32768.0f && sy <= 32768.0f)) {
            return 0;
        }
        if (sx < loX) {
            loX = sx;
        }
        if (sx > hiX) {
            hiX = sx;
        }
        if (sy < loY) {
            loY = sy;
        }
        if (sy > hiY) {
            hiY = sy;
        }
    }
    if (hiX <= 0.0f || loX >= (float)ZR_GAME_WIDTH || hiY <= 0.0f || loY >= (float)ZR_GAME_HEIGHT) {
        return 0;
    }
    *minX = loX;
    *maxX = hiX;
    return 1;
}

/* PORT: returns 1 when the 2D sprite lines of one scheduler contain multiple live sprites whose
 * combined horizontal span covers the full 4:3 width (e.g. 2-half, 4-quadrant, multi-particle
 * speedlines, or a full-width veil paired with partial-width flashes). */
static int svSchedulerIsWide2d(const SchedulerState *scheduler) {
    SefParticle *particles = x1_sevGetPtAllocator2(0);
    float minX = 1.0e9f;
    float maxX = -1.0e9f;
    int spriteCount = 0;
    int nonFullCount = 0;
    int groupIndex;
    int effectIndex;
    int remaining;

    for (groupIndex = 0; groupIndex < SEF_EFFECT_COUNT; groupIndex++) {
        const EffectData *group = &scheduler->effects[groupIndex];

        if (group->frame == 0) {
            continue;
        }
        for (effectIndex = 0; effectIndex < SEF_EFFECT_LINE_COUNT; effectIndex++) {
            int lineIndex = group->lineHandles[effectIndex];
            const SefLineData *line;

            if (lineIndex < 0) {
                continue;
            }
            line = (const SefLineData *)x1_sefGetLineAdr(lineIndex);
            if (line == 0 || !svLineIs2D(line)) {
                continue;
            }
            for (remaining = 0; remaining < SEF_LINE_PARTICLE_COUNT; remaining++) {
                int index = line->particles[remaining];
                const SefParticle *item;
                float qMinX;
                float qMaxX;

                if (index < 0) {
                    continue;
                }
                item = &particles[index];
                if (item->color[3] == 0 || item->anim.renderType != SV_RENDER_SPRITE) {
                    continue;
                }
                if (svParticleImage(item) == 0) {
                    continue;
                }
                if (!svParticle2dXBounds(item, &qMinX, &qMaxX)) {
                    continue;
                }
                if (qMinX < minX) {
                    minX = qMinX;
                }
                if (qMaxX > maxX) {
                    maxX = qMaxX;
                }
                spriteCount++;
                if (!(qMinX <= SV_WIDE_COVER_MARGIN && qMaxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN)) {
                    nonFullCount++;
                }
            }
        }
    }
    return spriteCount > 1 && nonFullCount > 0 && minX <= SV_WIDE_COVER_MARGIN &&
           maxX >= (float)ZR_GAME_WIDTH - SV_WIDE_COVER_MARGIN;
}

/*
 * Draws the effects of one scheduler slot. Unused or hidden slots are skipped.
 * Slots with flag 0x2 set take the transformed path outside the 2D pass, which
 * can cull effects against the view volume.
 */
static void x1_sefDrawSchedulerEffect(int schedulerIndex) {
    SchedulerState *scheduler = &x1_sefGetScheduler()[schedulerIndex];
    SefBattleData *battleData = (SefBattleData *)x1_sefGetBattleData();
    StudioCamera *camera;
    int drawMode = _draw3D;
    int groupIndex;
    int effectIndex;

    if (scheduler->inUse == 0 || scheduler->display == 0) {
        return;
    }

    camera = x1_xglStudioGetActiveCamera();
    svDrawerSetCamera(&svDrawer, camera);

    battleData->flags = scheduler->flags;
    battleData->attached = scheduler->flags & 2;
    /* Plain path: each effect line is drawn in place. */
    if ((scheduler->flags & 2) == 0 || drawMode == 1) {
        svWide2dStretch = 0;
        if (drawMode == 1 && x1_frame_picture_extend() > 0 && (!svScissorEnable || svScissorFullWidth)) {
            svWide2dStretch = svSchedulerIsWide2d(scheduler);
        }
        QuadwordCopyT0(&battleData->startPosition, &scheduler->position);
        for (groupIndex = 0; groupIndex < SEF_EFFECT_COUNT; groupIndex++) {
            EffectData *group = &scheduler->effects[groupIndex];

            if (group->frame == 0) {
                continue;
            }
            for (effectIndex = 0; effectIndex < SEF_EFFECT_LINE_COUNT; effectIndex++) {
                int lineIndex = group->lineHandles[effectIndex];

                if (lineIndex >= 0) {
                    x1_sefDrawParticleList(x1_sefGetLineAdr(lineIndex));
                }
            }
        }
        svWide2dStretch = 0;
    } else {
        Matrix4 localTransform;
        Vector4 position;
        SvParticleListCfContext context;
        float matrixScale;

        /* Transformed path: effects are placed with the scheduler matrix. */
        memset(&context, 0, sizeof(context));
        context.draw.textureCoordinates = stqTbl_004CBEA0;
        context.schedulerVariant = (unsigned short)scheduler->flags & 0x10;
        context.draw.place = &localTransform;
        if (scheduler->caster != 0 || scheduler->casterUnit != 0) {
            x1_MMathMulMatrix(&localTransform, &scheduler->worldMatrix, &scheduler->localMatrix);
            matrixScale = x1_sefGetMatrixScale(&localTransform[0][0]);
        } else {
            QuadwordCopyMatrixT0(&localTransform, &scheduler->localMatrix);
            matrixScale = scheduler->scale.x;
        }
        battleData->effectSpeed = scheduler->effectSpeed * matrixScale;

        for (groupIndex = 0; groupIndex < SEF_EFFECT_COUNT; groupIndex++) {
            EffectData *group = &scheduler->effects[groupIndex];

            if (group->frame == 0) {
                continue;
            }
            for (effectIndex = 0; effectIndex < SEF_EFFECT_LINE_COUNT; effectIndex++) {
                int lineIndex = group->lineHandles[effectIndex];

                if (lineIndex >= 0) {
                    SefLineData *effect = x1_sefGetLineAdr(lineIndex);

                    context.draw.place = &localTransform;
                    context.draw.scaleMultiplier = matrixScale;
                    if (svLineIs2D(effect)) {
                        _nEffect2D++;
                        x1__imageMapper.referenceImages[_nowImage].words[1]++;
                    } else if ((effect->line_flags & 0x400) != 0) {
                        x1_sefDrawParticleListCf(effect, &context, scheduler);
                    } else {
                        x1_MMathApplyMatrix(&position, &localTransform, &effect->position);
                        position.w = battleData->effectSpeed;
                        if (context.schedulerVariant != 0 && drawMode == 0 &&
                            x1_sefClipViewVolume(&position, camera) != 0) {
                            continue;
                        }
                        x1_sefDrawParticleListCf(effect, &context, scheduler);
                    }
                }
            }
        }
    }
}

/*
 * Draws the in-use scheduler slots of effect category `eftCate`. `eftNo` 0
 * accepts any effect, otherwise the effect must match the cached effect number.
 */
static void svDrawSchedulerBlk(int eftCate, int eftNo) {
    short effectId;
    int schedulerIndex;
    SchedulerState *record;

    record = x1_sefGetScheduler();
    for (schedulerIndex = 0; schedulerIndex < SEF_SCHEDULER_COUNT; schedulerIndex++, record++) {
        if (record->inUse != 0) {
            effectId = record->effectNo;
            if (eft_5 != effectId) {
                eft_5 = effectId;
                x1_srsAnalyzeEftNo(effectId, &charID_3, &eftCate_4);
            }
            if (eftCate_4 == eftCate && (eftNo == 0 || (eftNo > 0 && eftNo == eft_5))) {
                x1_SGsSetZTestEnv(((record->flags >> 2) ^ 1) & 1);
                x1_sefDrawSchedulerEffect(schedulerIndex);
            }
        }
    }
}

static void svDrawAlters(int layer) {
    if (_draw3D == 0) {
        x1_sdvDrawAlters(layer);
    }
}

static void svDrawMissile(int category) {
    if (_draw3D == 0) {
        if (x1__scMslCate == category) {
            x1_MEfObjExec2nd();
        }
    }
}

/*
 * Draws the particle groups in order: image, weapon, combo, battle image, CF
 * image, then effects. Each group's pictures are made resident before its
 * particles are drawn. In the 2D pass the weapon, combo, battle and effect
 * groups are drawn only when reference images were counted.
 */
static void svDrawSchedulerParticle(void) {
    int drawMode = _draw3D;
    int resourceType;
    int effectCount;

    x1_SGsInitEnv();
    if (x1__imageMapper.typeLists[SRS_RES_IMAGE].entryCount > 0) {
        x1_svLoadImageList(&x1__imageMapper.typeLists[SRS_RES_IMAGE]);
        svDrawSchedulerBlk(SRS_RES_IMAGE, 0);
    }
    svDrawMissile(SRS_RES_IMAGE);

    if (drawMode != 1 || (int)x1__imageMapper.referenceImages[SRS_RES_BATTLE_IMAGE].words[1] > 0 ||
        (int)x1__imageMapper.referenceImages[SRS_RES_WEAPON].words[1] > 0) {
        for (resourceType = SRS_RES_WEAPON; resourceType <= SRS_RES_WEAPON + 8; resourceType++) {
            if (x1__imageMapper.typeLists[resourceType].entryCount > 0) {
                x1_svLoadImageList(&x1__imageMapper.typeLists[resourceType]);
            }
        }
        svDrawSchedulerBlk(SRS_RES_WEAPON, 0);
        svDrawAlters(SRS_RES_WEAPON);
    }
    svDrawMissile(SRS_RES_WEAPON);

    if (drawMode != 1 || (int)x1__imageMapper.referenceImages[SRS_RES_BATTLE_IMAGE].words[1] > 0 ||
        (int)x1__imageMapper.referenceImages[SRS_RES_COMBO].words[1] > 0) {
        for (resourceType = SRS_RES_COMBO; resourceType <= SRS_RES_COMBO + 2; resourceType++) {
            if (x1__imageMapper.typeLists[resourceType].entryCount > 0) {
                x1_svLoadImageList(&x1__imageMapper.typeLists[resourceType]);
            }
        }
        svDrawSchedulerBlk(SRS_RES_COMBO, 0);
        svDrawAlters(SRS_RES_COMBO);
    }
    svDrawMissile(SRS_RES_COMBO);

    if ((drawMode != 1 || (int)x1__imageMapper.referenceImages[SRS_RES_BATTLE_IMAGE].words[1] > 0) &&
        x1__imageMapper.typeLists[SRS_RES_BATTLE_IMAGE].entryCount > 0) {
        x1_svLoadImageList(&x1__imageMapper.typeLists[SRS_RES_BATTLE_IMAGE]);
        svDrawSchedulerBlk(SRS_RES_BATTLE_IMAGE, 0);
    }
    svDrawAlters(SRS_RES_BATTLE_IMAGE);
    svDrawMissile(SRS_RES_BATTLE_IMAGE);

    if (x1__imageMapper.typeLists[SRS_RES_CF_IMAGE].entryCount > 0) {
        x1_svLoadImageList(&x1__imageMapper.typeLists[SRS_RES_CF_IMAGE]);
        svDrawSchedulerBlk(SRS_RES_CF_IMAGE, 0);
    }

    /* Effect types: each one is drawn with the effect number loaded for it. */
    for (resourceType = SRS_RES_EFFECT; resourceType < SRS_RES_COUNT; resourceType++) {
        if (x1__imageMapper.typeLists[resourceType].entryCount > 0 &&
            (drawMode != 1 || (int)x1__imageMapper.referenceImages[resourceType].words[1] > 0)) {
            x1_svLoadImageList(&x1__imageMapper.typeLists[resourceType]);
            effectCount = x1__srsMemRes.no[resourceType];
            if (effectCount > 0) {
                svDrawSchedulerBlk(SRS_RES_EFFECT, effectCount);
            }
        }
    }
    x1_SGsRestoreEnv();
}

/* Runs the 2D particle pass when 2D effects were counted. */
void x1_svDrawScheduler2D(void) {
    if (_nEffect2D != 0) {
        _nowImage = 0;
        _draw3D = 1;
        svDrawSchedulerParticle();
    }
}

void x1_svDrawScheduler(void) {
    _draw3D = 0;
    _nEffect2D = 0;
    _nowImage = 0;
    svDrawSchedulerParticle();
}

/*
 * Runs the 3D particle pass: clears the reference-image slots, draws each
 * resource group with its reference image index (_nowImage), then runs MEfObjExec1st.
 */
void x1_svDrawScheduler3D(void) {
    int type;

    _draw3D = 2;
    svInitRefImage();
    x1_SGsInitEnv();
    if (x1__imageMapper.typeLists[SRS_RES_IMAGE].entryCount > 0) {
        _nowImage = SRS_RES_IMAGE;
        svDrawSchedulerBlk(SRS_RES_IMAGE, 0);
    }
    _nowImage = SRS_RES_WEAPON;
    svDrawSchedulerBlk(SRS_RES_WEAPON, 0);
    _nowImage = SRS_RES_COMBO;
    svDrawSchedulerBlk(SRS_RES_COMBO, 0);
    _nowImage = SRS_RES_BATTLE_IMAGE;
    svDrawSchedulerBlk(SRS_RES_BATTLE_IMAGE, 0);
    _nowImage = SRS_RES_CF_IMAGE;
    svDrawSchedulerBlk(SRS_RES_CF_IMAGE, 0);
    for (type = SRS_RES_EFFECT; type < SRS_RES_COUNT; type++) {
        if (x1__imageMapper.typeLists[type].entryCount > 0) {
            short effectNumber = x1__srsMemRes.no[type];
            if (effectNumber > 0) {
                _nowImage = type;
                svDrawSchedulerBlk(SRS_RES_EFFECT, effectNumber);
            }
        }
    }
    x1_MEfObjExec1st();
    x1_SGsRestoreEnv();
}

/* For the achievements (port/x1_achievements.c): the draw passes' counters per type list. */
const void *x1_achDrawCounters(void) {
    return x1__imageMapper.referenceImages;
}
