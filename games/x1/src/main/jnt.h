/*
 * Declarations of src/main/jnt.c that the other animation files use.
 */

#ifndef SRC_MAIN_JNT_H
#define SRC_MAIN_JNT_H

#include "main/jnt.h"

int x1_JNT_getFlags(void);
void x1_JNT_setMatrix(JntMatrixBuffer matrix_buffer);
void x1_JNT_setMatrix2(JntMatrixBuffer matrix_buffer, JntMatrixSelect matrix_select);
void x1_JNT_setInterpMatrix(JntMatrixBuffer matrix_buffer, float interpolation);
void x1_JNT_onSmoothHair(void);
void x1_JNT_offSmoothHair(void);

void *x1_JNT_getAccessories(JntMoveResource *move);
void x1_JNT_readAttribute(void *work_address, void *attribute_buffer);
void x1_JNT_setModelMatrix(void);
void x1_JNT_applyModelMatrix(void);
int x1_JNT_getMoveElement(void *move);
void x1_JNT_setModel(void *model, JntHairIdSource *joint);
void x1_JNT_setFCurve(void *pack, unsigned int channel_index);
void x1_JNT_setFCurve2(void *pack, void *matrix_buffer, unsigned int channel_index);
void x1_JNT_getRootTrans(void *destination);
void x1_JNT_getRootRotate(void *destination);
void x1_JNT_getRootScale(void *destination);
int x1_JNT_startProduction(float current_frame, JntProducer *producer, void *x1_actor);
void x1_JNT_resetHair(void);
int x1_JNT_setInterrupt(JntWork *work, JntProducer *producer);
JntProductionConsumer x1_JNT_getFilter(void *work, JntProducer *producer);

JntStaticChannel *x1_JNT_getStaticVal(JntWork *work, JntStaticChannel *channel);
void *x1_JNT_getStaticVal2(JntWork *work, JntStaticChannel *channel);
JntStaticChannel *x1_JNT_getVal(JntWork *work, JntStaticChannel *channel, float frame);
JntStaticChannel *x1_JNT_getVal_staticChain(JntWork *work, JntStaticChannel *channel, float frame);
JntStaticChannel *x1_JNT_getVal2(JntWork *work, JntStaticChannel *channel, float frame);
JntStaticChannel *x1_JNT_getVal_HOGE2(JntWork *work, JntStaticChannel *channel, float frame);
JntStaticChannel *x1_JNT_constructMatrix(JntWork *work, JntStaticChannel *channel);
JntStaticChannel *x1_JNT_interpolate(JntWork *work, JntStaticChannel *channel);
JntStaticChannel *x1_JNT_setMDLMatrix(JntWork *work, JntStaticChannel *channel);

/* The consumers of this file. */
void *x1_JNT_computeMatrix(JntWork *work, JntStaticChannel *channel, void *argument);
void *x1_JNT_defaultConsumer(JntWork *work, JntStaticChannel *channel, void *argument);
void *x1_JNT_computeHair(JntWork *work, JntStaticChannel *channel, void *argument);

#endif /* SRC_MAIN_JNT_H */
