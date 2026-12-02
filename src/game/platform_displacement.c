#include <PR/ultratypes.h>

#include "engine/math_util.h"
#include "engine/surface_collision.h"
#include "level_update.h"
#include "object_fields.h"
#include "object_helpers.h"
#include "object_list_processor.h"
#include "platform_displacement.h"
#include "types.h"
#include "sm64.h"
#include "behavior_data.h"
#include "surface_terrains.h"
#include "game_init.h"

#include "config.h"

struct Object *gMarioPlatform = NULL;
static struct PlatformDisplacementInfo sMarioDisplacementInfo;
static Vec3f sMarioAmountDisplaced;
static struct Object *sMarioStickyPlatform;
static struct Object *sMarioCeilingPlatform;
static struct PlatformDisplacementInfo sMarioStickyDisplacementInfo;
static struct PlatformDisplacementInfo sMarioCeilingDisplacementInfo;
static u8 sPlatformHazardGraceFrames;

/* Match the existing airborne handlers; do not change Sticky action semantics. */
static s32 mario_is_sticky(void) {
    return gMarioState->prevAction == ACT_AIR_HIT_WALL
        && gMarioState->actionArg == 3
        && (gMarioState->action == ACT_BACKWARD_AIR_KB
            || gMarioState->action == ACT_FORWARD_AIR_KB
            || gMarioState->action == ACT_SOFT_BONK);
}

static s32 is_hazard_floor_type(s16 floorType) {
    return (floorType == SURFACE_CCM_DEATH1
         || floorType == SURFACE_INSTANT_QUICKSAND
         || floorType == SURFACE_INSTANT_MOVING_QUICKSAND
         || floorType == SURFACE_DEEP_QUICKSAND
         || floorType == SURFACE_DEEP_MOVING_QUICKSAND);
}

static s32 should_ignore_platform_for_falaser(struct Surface *floor) {
    if (floor == NULL || floor->type != SURFACE_CCM_FALASER || floor->object == NULL) {
        return FALSE;
    }

    // Restrict this special-case to the CCM boss arena only.
    if (gCurrLevelNum != LEVEL_CCM || gCurrAreaIndex != 5) {
        return FALSE;
    }

    // Only ignore the dedicated FALaser collision objects.
    return obj_has_behavior(floor->object, bhvCcmFALaserDamage)
        || obj_has_behavior(floor->object, bhvCcmFALaser);
}



/**
 * Determine if Mario is standing on a platform object, meaning that he is
 * within 4 units of the floor. Set his referenced platform object accordingly.
 */
void update_mario_platform(void) {
    struct Surface *floor;
    struct Object *previousPlatform = gMarioPlatform;
    f32 marioX, marioY, marioZ;
    f32 floorHeight;
    u32 awayFromFloor;

    if (gMarioObject == NULL) {
        return;
    }

    //! If Mario moves onto a rotating platform in a PU, the find_floor call
    //  will detect the platform and he will end up receiving a large amount
    //  of displacement since he is considered to be far from the platform's
    //  axis of rotation.

    marioX = gMarioObject->oPosX;
    marioY = gMarioObject->oPosY;
    marioZ = gMarioObject->oPosZ;
    floorHeight = find_floor(marioX, marioY, marioZ, &floor);

    awayFromFloor =  absf(marioY - floorHeight) >= 4.0f;

    if (awayFromFloor) {
        /* Preserve the existing hazard-floor tolerance, for floor platforms only. */
        if (previousPlatform != NULL && floor != NULL
            && is_hazard_floor_type(floor->type) && sPlatformHazardGraceFrames > 0
            && (previousPlatform->activeFlags & ACTIVE_FLAG_ACTIVE)
            && previousPlatform->header.gfx.throwMatrix != NULL) {
            gMarioPlatform = previousPlatform;
            gMarioObject->platform = previousPlatform;
            sPlatformHazardGraceFrames--;
        } else {
            gMarioPlatform = NULL;
            gMarioObject->platform = NULL;
            sPlatformHazardGraceFrames = 0;
        }
    } else {
        if (floor != NULL && floor->object != NULL && !should_ignore_platform_for_falaser(floor)) {
            sPlatformHazardGraceFrames = 2;
            gMarioPlatform = floor->object;
            gMarioObject->platform = floor->object;
            // If this is the first frame of Mario standing on the platform,
            // then initialise his platform displacement info struct
            if ((floor->object != sMarioDisplacementInfo.prevPlatform) || (gGlobalTimer != sMarioDisplacementInfo.prevTimer)) {
                update_platform_displacement_info(&sMarioDisplacementInfo, gMarioState->pos, gMarioState->faceAngle[1], floor->object);
            }
        } else {
            gMarioPlatform = NULL;
            gMarioObject->platform = NULL;
            sPlatformHazardGraceFrames = 0;
        }
    }

    /* Keep attachment histories independent from the ordinary floor platform. */
    sMarioStickyPlatform = mario_is_sticky() && gMarioState->wall != NULL
        && gMarioState->wall->type == SURFACE_STICKY ? gMarioState->wall->object : NULL;
    if (sMarioStickyPlatform == NULL) {
        sMarioStickyDisplacementInfo.prevPlatform = NULL;
    }
    sMarioCeilingPlatform = (gMarioState->action & ACT_FLAG_HANGING)
        && gMarioState->ceil != NULL ? gMarioState->ceil->object : NULL;
    if (sMarioCeilingPlatform == NULL) {
        sMarioCeilingDisplacementInfo.prevPlatform = NULL;
    }
}

/**
 * Set the values in the platform displacement struct for use next frame
 */
void update_platform_displacement_info(struct PlatformDisplacementInfo *displaceInfo, Vec3f pos, s16 yaw, struct Object *platform) {
    Vec3f scaledPos, yawVec, localPos;

    // Avoid a crash if the platform unloaded its collision while stood on or is static
    if (platform->header.gfx.throwMatrix == NULL) return;

    // Update position
    vec3_diff(localPos, pos, (*platform->header.gfx.throwMatrix)[3]);
    linear_mtxf_transpose_mul_vec3(*platform->header.gfx.throwMatrix, scaledPos, localPos);
    vec3_quot(displaceInfo->prevTransformedPos, scaledPos, platform->header.gfx.scale);
    vec3_copy(displaceInfo->prevPos, pos);

    // Update yaw
    vec3_set(yawVec, sins(yaw), 0, coss(yaw));
    linear_mtxf_transpose_mul_vec3(*platform->header.gfx.throwMatrix, displaceInfo->prevTransformedYawVec, yawVec);
    displaceInfo->prevYaw = yaw;

    // Update platform and timer
    displaceInfo->prevPlatform = platform;
    displaceInfo->prevTimer = gGlobalTimer;
}

/**
 * Apply one frame of platform displacement to Mario or an object using the given
 * platform.
 */
void apply_platform_displacement(struct PlatformDisplacementInfo *displaceInfo, Vec3f pos, s16 *yaw, struct Object *platform) {
    Vec3f posDifference;
    Vec3f yawVec;
    Vec3f scaledPos;
    // Determine how much Mario turned on his own since last frame
    s16 yawDifference = *yaw - displaceInfo->prevYaw;

    // Avoid a crash if the platform unloaded its collision while stood on or is static
    if (platform->header.gfx.throwMatrix == NULL) return;

    // Determine how far Mario moved on his own since last frame
    vec3_diff(posDifference, pos, displaceInfo->prevPos);

    if ((platform == displaceInfo->prevPlatform) && (gGlobalTimer == displaceInfo->prevTimer + 1)) {
        // For certain objects, only use velocity for displacement rather than the transform
        // E.g. TTC treadmills
        if (platform->oFlags & OBJ_FLAG_NO_AUTO_DISPLACEMENT) {
            pos[0] += platform->oVelX;
            pos[1] += platform->oVelY;
            pos[2] += platform->oVelZ;
        } else {
            // Transform from relative positions to world positions
            vec3_prod(scaledPos, displaceInfo->prevTransformedPos, platform->header.gfx.scale);
            linear_mtxf_mul_vec3(*platform->header.gfx.throwMatrix, pos, scaledPos);
            vec3_add(pos, (*platform->header.gfx.throwMatrix)[3]);

            // Add on how much Mario moved in the previous frame
            vec3_add(pos, posDifference);

            // Calculate new yaw
            linear_mtxf_mul_vec3(*platform->header.gfx.throwMatrix, yawVec, displaceInfo->prevTransformedYawVec);
            *yaw = atan2s(yawVec[2], yawVec[0]) + yawDifference;
        }
    }

    Vec3f oldPos;
    vec3_sum(oldPos, displaceInfo->prevPos, posDifference);
    update_platform_displacement_info(displaceInfo, pos, *yaw, platform);

    // If the object is Mario, set inertia
    if (pos == gMarioState->pos) {
        vec3_diff(sMarioAmountDisplaced, pos, oldPos);
    }
}

/* Preserve Serene Fusion attachment transforms, independently of floor physics. */
static void scale_vec3f(Vec3f dst, Vec3f src, Vec3f scale, u32 doInverted) {
    if (doInverted) {
        dst[0] = src[0] / scale[0];
        dst[1] = src[1] / scale[1];
        dst[2] = src[2] / scale[2];
    } else {
        dst[0] = src[0] * scale[0];
        dst[1] = src[1] * scale[1];
        dst[2] = src[2] * scale[2];
    }
}

/**
 * Apply one frame of platform displacement to Mario or an object using the given
 * platform.
 */
static void apply_attached_platform_displacement(struct PlatformDisplacementInfo *displaceInfo, Vec3f pos, s16 *yaw, struct Object *platform) {
    Vec3f platformPos;
    Vec3f posDifference;
    Vec3f yawVec;
    Vec3f scaledPos;
    // Determine how much Mario turned on his own since last frame
    s16 yawDifference = *yaw - displaceInfo->prevYaw;

    // Avoid a crash if the platform unloaded its collision while stood on
    if (platform->header.gfx.throwMatrix == NULL) return;

    vec3f_copy(platformPos, (*platform->header.gfx.throwMatrix)[3]);

    // Determine how far Mario moved on his own since last frame
    vec3f_copy(posDifference, pos);
    vec3f_sub(posDifference, displaceInfo->prevPos);

    if ((platform == displaceInfo->prevPlatform) && (gGlobalTimer == displaceInfo->prevTimer + 1)) {
        // Transform from relative positions to world positions
        scale_vec3f(scaledPos, displaceInfo->prevTransformedPos, platform->header.gfx.scale, FALSE);
        linear_mtxf_mul_vec3f(*platform->header.gfx.throwMatrix, pos, scaledPos);

        // Add on how much Mario moved in the previous frame
        vec3f_add(pos, posDifference);

        // Calculate new yaw
        linear_mtxf_mul_vec3f(*platform->header.gfx.throwMatrix, yawVec, displaceInfo->prevTransformedYawVec);
        *yaw = atan2s(yawVec[2], yawVec[0]) + yawDifference;
    } else {
        // First frame of standing on the platform, don't calculate a new position
        vec3f_sub(pos, platformPos);
    }

    // Apply velocity-based displacement for certain objects (like the TTC Treadmills)
    if (platform->oFlags & OBJ_FLAG_VELOCITY_PLATFORM) {
        pos[0] += platform->oVelX;
        pos[1] += platform->oVelY;
        pos[2] += platform->oVelZ;
    }

    // Transform from world positions to relative positions for use next frame
    linear_mtxf_transpose_mul_vec3f(*platform->header.gfx.throwMatrix, scaledPos, pos);
    scale_vec3f(displaceInfo->prevTransformedPos, scaledPos, platform->header.gfx.scale, TRUE);
    vec3f_add(pos, platformPos);

    // If the object is Mario, set inertia
    if (pos == gMarioState->pos) {
        vec3f_copy(sMarioAmountDisplaced, pos);
        vec3f_sub(sMarioAmountDisplaced, displaceInfo->prevPos);
        vec3f_sub(sMarioAmountDisplaced, posDifference);

        // Make sure inertia isn't set on the first frame otherwise the previous value isn't cleared
        if ((platform != displaceInfo->prevPlatform) || (gGlobalTimer != displaceInfo->prevTimer + 1)) {
            vec3_zero(sMarioAmountDisplaced);
        }
    }

    // Update info for next frame
    // Update position
    vec3f_copy(displaceInfo->prevPos, pos);

    // Set yaw info
    vec3f_set(yawVec, sins(*yaw), 0, coss(*yaw));
    linear_mtxf_transpose_mul_vec3f(*platform->header.gfx.throwMatrix, displaceInfo->prevTransformedYawVec, yawVec);
    displaceInfo->prevYaw = *yaw;

    // Update platform and timer
    displaceInfo->prevPlatform = platform;
    displaceInfo->prevTimer = gGlobalTimer;
}


// Doesn't change in the code, set this to FALSE if you don't want inertia
u8 gDoInertia = TRUE;

static u8 sShouldApplyInertia = FALSE;
static u8 sInertiaFirstFrame = FALSE;

/**
 * Apply inertia based on Mario's last platform.
 */
static void apply_mario_inertia(void) {
#ifdef MARIO_INERTIA_UPWARD
    // On the first frame of leaving the ground, boost Mario's y velocity
    if (sInertiaFirstFrame) {
        if (sMarioAmountDisplaced[1] > 0.0f) {
            gMarioState->vel[1] += sMarioAmountDisplaced[1];
        }
    }
#endif

#ifdef MARIO_INERTIA_LATERAL
    // Apply sideways inertia
    gMarioState->pos[0] += sMarioAmountDisplaced[0];
    gMarioState->pos[2] += sMarioAmountDisplaced[2];

    // Drag
    sMarioAmountDisplaced[0] *= 0.97f;
    sMarioAmountDisplaced[2] *= 0.97f;
#endif

    // Stop applying inertia once Mario has landed, or when ground pounding
    if (!(gMarioState->action & ACT_FLAG_AIR) || (gMarioState->action == ACT_GROUND_POUND)) {
        sShouldApplyInertia = FALSE;
    }
}

/**
 * Apply platform displacement or inertia if required.
 */
void apply_mario_platform_displacement(void) {
    struct Object *platform;

    platform = gMarioPlatform;
    if (!(gTimeStopState & TIME_STOP_ACTIVE) && gMarioObject != NULL) {
        if (mario_is_sticky() || (gMarioState->action & ACT_FLAG_HANGING)) {
            struct PlatformDisplacementInfo *info;
            Vec3f savedFloorDisplacement;
            if (mario_is_sticky()) {
                platform = sMarioStickyPlatform;
                info = &sMarioStickyDisplacementInfo;
            } else {
                platform = sMarioCeilingPlatform;
                info = &sMarioCeilingDisplacementInfo;
            }
            sShouldApplyInertia = FALSE;
            sInertiaFirstFrame = FALSE;
            if (platform != NULL && (platform->activeFlags & ACTIVE_FLAG_ACTIVE)
                && platform->header.gfx.throwMatrix != NULL) {
                vec3_copy(savedFloorDisplacement, sMarioAmountDisplaced);
                apply_attached_platform_displacement(info, gMarioState->pos,
                                                    &gMarioState->faceAngle[1], platform);
                vec3_copy(sMarioAmountDisplaced, savedFloorDisplacement);
            }
        } else if (platform != NULL) {
            apply_platform_displacement(&sMarioDisplacementInfo, gMarioState->pos, &gMarioState->faceAngle[1], platform);
            sShouldApplyInertia = TRUE;
            sInertiaFirstFrame = TRUE;
        } else if (sShouldApplyInertia && gDoInertia) {
            apply_mario_inertia();
            sInertiaFirstFrame = FALSE;
        }
    }
}

/**
 * Set Mario's platform to NULL.
 */
void clear_mario_platform(void) {
    gMarioPlatform = NULL;
    sMarioStickyPlatform = NULL;
    sMarioCeilingPlatform = NULL;
    sMarioDisplacementInfo.prevPlatform = NULL;
    sMarioStickyDisplacementInfo.prevPlatform = NULL;
    sMarioCeilingDisplacementInfo.prevPlatform = NULL;
    sPlatformHazardGraceFrames = 0;
    sShouldApplyInertia = FALSE;
    sInertiaFirstFrame = FALSE;
    vec3_zero(sMarioAmountDisplaced);
}
