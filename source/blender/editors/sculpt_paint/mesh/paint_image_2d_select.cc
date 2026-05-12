/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#include "MEM_guardedalloc.h"

#include "BLI_math_vector.h"
#include "BLI_rect.h"
#include "BLI_utildefines.h"

#include "DNA_scene_types.h"

#include "BKE_context.hh"
#include "BKE_library.hh"
#include "BKE_paint.hh"

#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

#include "DNA_ID.h"
#include "BKE_main.hh"
#include "DEG_depsgraph.hh"

#include "WM_api.hh"
#include "WM_types.hh"
#include "GPU_texture.hh"

#include "UI_view2d.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"

#include "ED_image.hh"
#include "ED_screen.hh"
#include "ED_select_utils.hh"

#include "../paint_intern.hh"

namespace blender {

static void image_paint_selection_reset(bContext *C)
{
  Scene *scene = CTX_data_scene(C);
  ED_image_paint_selection_mask_free(scene);
  scene->toolsettings->imapaint.use_selection_mask = false;

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  DEG_id_tag_update(&scene->id, ID_RECALC_SYNC_TO_EVAL);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  SpaceImage *sima = CTX_wm_space_image(C);
  if (sima && sima->image) {
    WM_event_add_notifier(C, NC_IMAGE | NA_EDITED, sima->image);
  }
}

/**
 * Poll function for image paint selection tools.
 * Unlike image_texture_paint_poll, this doesn't check if the active tool is a brush.
 */
static bool image_paint_selection_poll(bContext *C)
{
  SpaceImage *sima = CTX_wm_space_image(C);
  if (!sima) {
    return false;
  }

  /* Check if we're in paint mode. */
  if (sima->mode != SI_MODE_PAINT) {
    return false;
  }

  /* Check if image is editable. */
  if (sima->image != nullptr &&
      (!ID_IS_EDITABLE(sima->image) || ID_IS_OVERRIDE_LIBRARY(sima->image)))
  {
    return false;
  }

  /* Check if we're in the correct region. */
  const ARegion *region = CTX_wm_region(C);
  if (region->regiontype != RGN_TYPE_WINDOW) {
    return false;
  }

  return true;
}

/**
 * Get or create the selection mask for the current scene.
 * The mask is stored in normalized space with a fixed resolution,
 * independent of the actual image resolution.
 */
ImBuf *ED_image_paint_selection_mask_get(Scene *scene)
{
  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;

  /* Use a fixed resolution for the mask. */
  constexpr int MASK_RESOLUTION = 4096;

  if (imapaint->selection_mask) {
    ImBuf *mask = static_cast<ImBuf *>(imapaint->selection_mask);
    /* Mask already exists with correct resolution. */
    if (mask->x == MASK_RESOLUTION && mask->y == MASK_RESOLUTION) {
      return mask;
    }
    /* Wrong resolution, recreate. */
    ED_image_paint_selection_mask_free(scene);
  }

  /* Create a 1-channel float mask with fixed resolution. */
  ImBuf *mask = IMB_allocImBuf(MASK_RESOLUTION, MASK_RESOLUTION, 32, IB_float_data);
  IMB_alloc_float_pixels(mask, 1);
  imapaint->selection_mask = mask;

  /* Initialize with 0.0 (nothing selected). */
  memset(mask->float_buffer.data, 0, (size_t)MASK_RESOLUTION * MASK_RESOLUTION * sizeof(float));

  return mask;
}

void ED_image_paint_selection_mask_free(Scene *scene)
{
  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  if (imapaint->selection_mask) {
    IMB_freeImBuf(static_cast<ImBuf *>(imapaint->selection_mask));
    imapaint->selection_mask = nullptr;
  }
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }
}

/* -------------------------------------------------------------------- */
/* Select All Operator */

static wmOperatorStatus image_select_all_exec(bContext *C, wmOperator * /*op*/)
{
  Scene *scene = CTX_data_scene(C);
  
  ImBuf *mask = ED_image_paint_selection_mask_get(scene);
  if (!mask) {
    return OPERATOR_CANCELLED;
  }

  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  imapaint->use_selection_mask = 1;

  /* Fill with 1.0f */
  float *data = mask->float_buffer.data;
  for (int i = 0; i < mask->x * mask->y; i++) {
    data[i] = 1.0f;
  }

  /* Tag texture for update. */
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  return OPERATOR_FINISHED;
}

void PAINT_OT_image_select_all(wmOperatorType *ot)
{
  ot->name = "Select All";
  ot->idname = "PAINT_OT_image_select_all";
  ot->description = "Select the entire image as a mask";
  ot->exec = image_select_all_exec;
  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;
}

static wmOperatorStatus image_select_invert_exec(bContext *C, wmOperator * /*op*/)
{
  Scene *scene = CTX_data_scene(C);

  ImBuf *mask = ED_image_paint_selection_mask_get(scene);
  if (!mask) {
    return OPERATOR_CANCELLED;
  }

  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  imapaint->use_selection_mask = 1;

  float *data = mask->float_buffer.data;
  for (int i = 0; i < mask->x * mask->y; i++) {
    data[i] = 1.0f - data[i];
  }

  /* Tag texture for update. */
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  return OPERATOR_FINISHED;
}

void PAINT_OT_image_select_invert(wmOperatorType *ot)
{
  ot->name = "Invert Selection";
  ot->idname = "PAINT_OT_image_select_invert";
  ot->description = "Invert the current selection mask";

  ot->exec = image_select_invert_exec;
  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;
}

/* -------------------------------------------------------------------- */
/* Select None Operator */

static wmOperatorStatus image_select_none_exec(bContext *C, wmOperator * /*op*/)
{
  Scene *scene = CTX_data_scene(C);
  ED_image_paint_selection_mask_free(scene);
  scene->toolsettings->imapaint.use_selection_mask = false;

  DEG_id_tag_update(&scene->id, ID_RECALC_SYNC_TO_EVAL);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  return OPERATOR_FINISHED;
}

void PAINT_OT_image_select_none(wmOperatorType *ot)
{
  ot->name = "Select None";
  ot->idname = "PAINT_OT_image_select_none";
  ot->description = "Deselect the entire image (remove mask)";
  ot->exec = image_select_none_exec;
  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;
}

/* -------------------------------------------------------------------- */
/* Select Box Operator */

static wmOperatorStatus image_select_box_exec(bContext *C, wmOperator *op)
{
  Scene *scene = CTX_data_scene(C);
  ARegion *region = CTX_wm_region(C);

  rctf rectf;
  WM_operator_properties_border_to_rctf(op, &rectf);

  if (BLI_rctf_size_x(&rectf) == 0.0f && BLI_rctf_size_y(&rectf) == 0.0f) {
    /* Click without drag: Deselect all. */
    image_paint_selection_reset(C);
    return OPERATOR_FINISHED;
  }

  ui::view2d_region_to_view_rctf(&region->v2d, &rectf, &rectf);

  const eSelectOp sel_op = eSelectOp(RNA_enum_get(op->ptr, "mode"));

  if (sel_op == SEL_OP_SET) {
    /* Clear mask before setting new selection. */
    ED_image_paint_selection_mask_free(scene);
  }

  ImBuf *mask = ED_image_paint_selection_mask_get(scene);
  if (!mask) {
    return OPERATOR_CANCELLED;
  }

  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  imapaint->use_selection_mask = 1;

  /* Convert from view space (absolute UVs) to mask space. */
  constexpr float MASK_UV_RANGE = 10.0f;
  int x1 = int((rectf.xmin / MASK_UV_RANGE) * mask->x);
  int y1 = int((rectf.ymin / MASK_UV_RANGE) * mask->y);
  int x2 = int((rectf.xmax / MASK_UV_RANGE) * mask->x);
  int y2 = int((rectf.ymax / MASK_UV_RANGE) * mask->y);

  float fill_value = (sel_op == SEL_OP_SUB) ? 0.0f : 1.0f;

  /* Fill the 1-channel float buffer directly. */
  float *data = mask->float_buffer.data;
  for (int y = y1; y < y2; y++) {
    for (int x = x1; x < x2; x++) {
      if (x >= 0 && x < mask->x && y >= 0 && y < mask->y) {
        data[y * mask->x + x] = fill_value;
      }
    }
  }

  /* Tag texture for update. */
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);
  ED_region_tag_redraw(region);

  return OPERATOR_FINISHED;
}

static wmOperatorStatus image_select_box_modal(bContext *C, wmOperator *op, const wmEvent *event)
{
  wmGesture *gesture = static_cast<wmGesture *>(op->customdata);
  if (gesture) {
    bool is_confirm = false;
    if (event->type == EVT_MODAL_MAP) {
      if (ELEM(event->val, GESTURE_MODAL_SELECT, GESTURE_MODAL_DESELECT)) {
        is_confirm = true;
      }
    }
    else if (event->type == LEFTMOUSE && event->val == KM_RELEASE) {
      is_confirm = true;
    }

    if (is_confirm) {
      rcti *rect = static_cast<rcti *>(gesture->customdata);
      if (rect->xmin == rect->xmax && rect->ymin == rect->ymax) {
        image_paint_selection_reset(C);
        WM_gesture_end(CTX_wm_window(C), gesture);
        op->customdata = nullptr;
        return OPERATOR_FINISHED;
      }
    }
  }
  return WM_gesture_box_modal(C, op, event);
}

void PAINT_OT_image_select_box(wmOperatorType *ot)
{
  ot->name = "Select Box";
  ot->idname = "PAINT_OT_image_select_box";
  ot->description = "Select a rectangular region of the image";

  ot->invoke = WM_gesture_box_invoke;
  ot->modal = image_select_box_modal;
  ot->exec = image_select_box_exec;
  ot->cancel = WM_gesture_box_cancel;

  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  WM_operator_properties_gesture_box(ot);
  WM_operator_properties_select_operation_simple(ot);
}

/* -------------------------------------------------------------------- */
/* Select Lasso Operator */

/**
 * Scanline fill algorithm for float buffer.
 */
static void fill_polygon_float(ImBuf *ibuf, Span<int2> points, float color)
{
  if (points.size() < 3) {
    return;
  }

  int width = ibuf->x;
  int height = ibuf->y;

  /* Scanline fill algorithm. */
  int min_y = points[0].y;
  int max_y = points[0].y;
  for (const int2 &p : points) {
    min_y = min_ii(min_y, p.y);
    max_y = max_ii(max_y, p.y);
  }

  min_y = max_ii(min_y, 0);
  max_y = min_ii(max_y, height - 1);

  Vector<int> intersections;
  for (int y = min_y; y <= max_y; y++) {
    intersections.clear();
    for (int i = 0; i < points.size(); i++) {
      int next = (i + 1) % points.size();
      int y1 = points[i].y;
      int y2 = points[next].y;
      if ((y1 <= y && y2 > y) || (y2 <= y && y1 > y)) {
        float x = (float)(y - y1) * (points[next].x - points[i].x) / (y2 - y1) + points[i].x;
        intersections.append((int)x);
      }
    }
    std::sort(intersections.begin(), intersections.end());

    for (int i = 0; i < intersections.size(); i += 2) {
      int x1 = max_ii(intersections[i], 0);
      int x2 = min_ii(intersections[i + 1], width - 1);
      float *row = &ibuf->float_buffer.data[y * width + x1];
      for (int x = x1; x <= x2; x++, row++) {
        *row = color;
      }
    }
  }
}

static wmOperatorStatus image_select_lasso_exec(bContext *C, wmOperator *op)
{
  Scene *scene = CTX_data_scene(C);
  ARegion *region = CTX_wm_region(C);

  Array<int2> mcoords = WM_gesture_lasso_path_to_array(C, op);
  if (mcoords.is_empty()) {
    return OPERATOR_CANCELLED;
  }

  if (mcoords.size() < 3) {
    /* Click or single point: Deselect all. */
    image_paint_selection_reset(C);
    return OPERATOR_FINISHED;
  }

  const eSelectOp sel_op = eSelectOp(RNA_enum_get(op->ptr, "mode"));

  if (sel_op == SEL_OP_SET) {
    ED_image_paint_selection_mask_free(scene);
  }

  ImBuf *mask = ED_image_paint_selection_mask_get(scene);
  if (!mask) {
    return OPERATOR_CANCELLED;
  }

  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  imapaint->use_selection_mask = 1;

  /* Convert screen coordinates to mask space. */
  constexpr float MASK_UV_RANGE = 10.0f;
  for (int2 &p : mcoords) {
    float co[2] = {float(p.x), float(p.y)};
    ui::view2d_region_to_view(&region->v2d, co[0], co[1], &co[0], &co[1]);
    p.x = int((co[0] / MASK_UV_RANGE) * mask->x);
    p.y = int((co[1] / MASK_UV_RANGE) * mask->y);
  }

  float color = (sel_op == SEL_OP_SUB) ? 0.0f : 1.0f;

  fill_polygon_float(mask, mcoords, color);

  /* Tag texture for update. */
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  return OPERATOR_FINISHED;
}

void PAINT_OT_image_select_lasso(wmOperatorType *ot)
{
  ot->name = "Select Lasso";
  ot->idname = "PAINT_OT_image_select_lasso";
  ot->description = "Select a lasso region of the image";

  ot->invoke = WM_gesture_lasso_invoke;
  ot->modal = WM_gesture_lasso_modal;
  ot->exec = image_select_lasso_exec;

  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  WM_operator_properties_gesture_lasso(ot);
  WM_operator_properties_select_operation_simple(ot);
}

/**
 * Fill a circle in float buffer.
 */
static void fill_circle_float(ImBuf *ibuf, int cx, int cy, int radius, float color)
{
  int width = ibuf->x;
  int height = ibuf->y;

  int x1 = max_ii(cx - radius, 0);
  int x2 = min_ii(cx + radius, width - 1);
  int y1 = max_ii(cy - radius, 0);
  int y2 = min_ii(cy + radius, height - 1);

  float r2 = (float)radius * radius;

  for (int y = y1; y <= y2; y++) {
    float dy = (float)(y - cy);
    float dy2 = dy * dy;
    for (int x = x1; x <= x2; x++) {
      float dx = (float)(x - cx);
      if (dx * dx + dy2 <= r2) {
        ibuf->float_buffer.data[y * width + x] = color;
      }
    }
  }
}

static wmOperatorStatus image_select_circle_exec(bContext *C, wmOperator *op)
{
  Scene *scene = CTX_data_scene(C);
  ARegion *region = CTX_wm_region(C);

  int mx = RNA_int_get(op->ptr, "x");
  int my = RNA_int_get(op->ptr, "y");
  int mradius = RNA_int_get(op->ptr, "radius");

  if (mradius <= 0) {
    /* Click without drag: Deselect all. */
    image_paint_selection_reset(C);
    return OPERATOR_FINISHED;
  }

  const eSelectOp sel_op = eSelectOp(RNA_enum_get(op->ptr, "mode"));

  ImBuf *mask = ED_image_paint_selection_mask_get(scene);
  if (!mask) {
    return OPERATOR_CANCELLED;
  }

  ImagePaintSettings *imapaint = &scene->toolsettings->imapaint;
  imapaint->use_selection_mask = 1;

  /* Convert center from region to view space, then to mask space. */
  constexpr float MASK_UV_RANGE = 10.0f;
  float co[2] = {float(mx), float(my)};
  ui::view2d_region_to_view(&region->v2d, co[0], co[1], &co[0], &co[1]);
  int cx = int((co[0] / MASK_UV_RANGE) * mask->x);
  int cy = int((co[1] / MASK_UV_RANGE) * mask->y);

  /* Convert radius from region to view space, then to mask space. */
  float co_r[2] = {float(mx + mradius), float(my)};
  ui::view2d_region_to_view(&region->v2d, co_r[0], co_r[1], &co_r[0], &co_r[1]);
  int rx = int(((co_r[0] - co[0]) / MASK_UV_RANGE) * mask->x);
  
  if (rx <= 0) rx = 1;

  float color = (sel_op == SEL_OP_SUB) ? 0.0f : 1.0f;

  fill_circle_float(mask, cx, cy, rx, color);

  /* Tag texture for update. */
  if (imapaint->selection_mask_display_tex) {
    GPU_texture_free(static_cast<gpu::Texture *>(imapaint->selection_mask_display_tex));
    imapaint->selection_mask_display_tex = nullptr;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_EDITORS);
  WM_event_add_notifier(C, NC_WINDOW, nullptr);

  return OPERATOR_FINISHED;
}

static wmOperatorStatus image_select_circle_modal(bContext *C, wmOperator *op, const wmEvent *event)
{
  wmGesture *gesture = static_cast<wmGesture *>(op->customdata);
  if (gesture) {
    bool is_confirm = false;
    if (event->type == EVT_MODAL_MAP) {
      if (ELEM(event->val, GESTURE_MODAL_SELECT, GESTURE_MODAL_DESELECT, GESTURE_MODAL_NOP)) {
        is_confirm = true;
      }
    }
    else if (event->type == LEFTMOUSE && event->val == KM_RELEASE) {
      is_confirm = true;
    }

    if (is_confirm) {
      rcti *rect = static_cast<rcti *>(gesture->customdata);
      /* Check if mouse moved from the start of the gesture. */
      if (abs(event->xy[0] - gesture->winrct.xmin - rect->xmin) < 2 &&
          abs(event->xy[1] - gesture->winrct.ymin - rect->ymin) < 2)
      {
        image_paint_selection_reset(C);
        WM_gesture_end(CTX_wm_window(C), gesture);
        op->customdata = nullptr;
        return OPERATOR_FINISHED;
      }
    }
  }
  return WM_gesture_circle_modal(C, op, event);
}

void PAINT_OT_image_select_circle(wmOperatorType *ot)
{
  ot->name = "Select Circle";
  ot->idname = "PAINT_OT_image_select_circle";
  ot->description = "Select a circular region of the image";

  ot->invoke = WM_gesture_circle_invoke;
  ot->modal = image_select_circle_modal;
  ot->exec = image_select_circle_exec;
  ot->cancel = WM_gesture_circle_cancel;

  ot->poll = image_paint_selection_poll;
  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  WM_operator_properties_gesture_circle(ot);
  WM_operator_properties_select_operation_simple(ot);
}

} // namespace blender
