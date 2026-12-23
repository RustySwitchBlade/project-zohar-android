/*
 * TU-local declarations of ov01/tu022 (src/ov01/m_ef.c).
 */

#ifndef SRC_OV01_M_EF_H
#define SRC_OV01_M_EF_H

#include "shared.h"
#include "main/act_1.h"
#include "ov01/m_ef.h"

/* Byte size of the fixed effect work buffer MEfCheckWorkSize validates a request against. */
#define MEF_WORK_BUFFER_SIZE 0x400

extern float x1_MMathMakeRandom2PI(void);

/*
 * mefCamParams: the camera of the effect objects, written each frame by MEfObjExec1st
 * (main/m_ef_obj.c): the studio camera and view matrix MMathRotTransPersClip projects with,
 * and basis, the camera's rotation the vertex makers turn their squares with.
 */
#include "main/m_ef_obj.h"

extern MEfObjCamParams x1_mefCamParams;

/* The bearings of the four corners MEfMake4Vertex2 places on a circle. */
typedef struct MEfCornerAngles {
    float angle[4];
} MEfCornerAngles;

extern const MEfCornerAngles x1_mefVertex2CornerTable;

extern int x1_MMathRotTransPersClip(Vector4 *destination, const StudioCamera *camera, const Matrix4 *matrix,
                                    const Vector4 *point);

/* Helpers of the main program's math library (src/main/m_math.c). */
extern Vector4 *x1_MMathApplyMatrix(Vector4 *destination, Matrix4 *matrix, const Vector4 *point);
extern Matrix4 *x1_MMathRotateMatrixYX(Matrix4 *destination, const Matrix4 *source, const Vector4 *angles);
extern Matrix4 *x1_MMathRotateMatrixY(Matrix4 *out, Matrix4 *matrix, float angle);
extern float x1_MMathMakeRandom(void);

extern float x1_MMathCalcLengthXZ(const Vector4 *vector);

/* The arc tangent of the main program (src/main/srs.c). */
extern float x1_srsAtan2(float deltaX, float deltaZ);

/* The warning logger of the main program and this file's overflow message. */
extern void x1_MOutputDebugStringWarn(const char *format, ...);
extern const char x1_efMEfCheckWorkSizeTheSizeOfHasOverflowedText[];

/* Entry points of the model library (src/main/nml_model_set.c). */
void x1_nmlModelEntry(NmlModel *model);

#endif /* SRC_OV01_M_EF_H */
