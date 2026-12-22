#include "vterm_internal.h"

#include <stdio.h>
#include <string.h>

#include "rect.h"
#include "utf8.h"

#define UNICODE_SPACE 0x20
#define UNICODE_LINEFEED 0x0a

#undef DEBUG_REFLOW

/* State of the pen at some moment in time, also used in a cell */
typedef struct
{
  /* After the bitfield */
  VTermColor   fg, bg;
  uint32_t uri;

  unsigned int bold      : 1;
  unsigned int underline : 2;
  unsigned int italic    : 1;
  unsigned int blink     : 1;
  unsigned int reverse   : 1;
  unsigned int conceal   : 1;
  unsigned int strike    : 1;
  unsigned int font      : 4; /* 0 to 9 */
  unsigned int small     : 1;
  unsigned int baseline  : 2;

  /* Extra state storage that isn't strictly pen-related */
  unsigned int protected_cell : 1;
  unsigned int dwl            : 1; /* on a DECDWL or DECDHL line */
  unsigned int dhl            : 2; /* on a DECDHL line (1=top 2=bottom) */
} ScreenPen;

/* Internal representation of a screen cell */
typedef struct
{
  uint32_t chars[VTERM_MAX_CHARS_PER_CELL];
  uint32_t cluster;
  ScreenPen pen;
} ScreenCell;

struct VTermScreen
{
  VTerm *vt;
  VTermState *state;

  const VTermScreenCallbacks *callbacks;
  void *cbdata;

  VTermDamageSize damage_merge;
  /* start_row == -1 => no damage */
  VTermRect damaged;
  VTermRect pending_scrollrect;
  int pending_scroll_downward, pending_scroll_rightward;

  int rows;
  int cols;

  unsigned int global_reverse : 1;
  unsigned int reflow : 1;

  /* Primary and Altscreen. buffers[1] is lazily allocated as needed */
  ScreenCell *buffers[2];

  /* buffer will == buffers[0] or buffers[1], depending on altscreen */
  ScreenCell *buffer;

  /* buffer for a single screen row used in scrollback storage callbacks */
  VTermScreenCell *sb_buffer;

  ScreenPen pen;
};

static inline void clearcell(const VTermScreen *screen, ScreenCell *cell)
{
  cell->chars[0] = 0;
  cell->cluster = 0;
  cell->pen = screen->pen;
  cell->pen.uri = 0;
}

static inline ScreenCell *getcell(const VTermScreen *screen, int row, int col)
{
  if(row < 0 || row >= screen->rows)
    return NULL;
  if(col < 0 || col >= screen->cols)
    return NULL;
  return screen->buffer + (screen->cols * row) + col;
}

static ScreenCell *alloc_buffer(VTermScreen *screen, int rows, int cols)
{
  ScreenCell *new_buffer = vterm_allocator_malloc(screen->vt, sizeof(ScreenCell) * rows * cols);

  for(int row = 0; row < rows; row++) {
    for(int col = 0; col < cols; col++) {
      clearcell(screen, &new_buffer[row * cols + col]);
    }
  }

  return new_buffer;
}

static void damagerect(VTermScreen *screen, VTermRect rect)
{
  VTermRect emit;

  switch(screen->damage_merge) {
  case VTERM_DAMAGE_CELL:
    /* Always emit damage event */
    emit = rect;
    break;

  case VTERM_DAMAGE_ROW:
    /* Emit damage longer than one row. Try to merge with existing damage in
     * the same row */
    if(rect.end_row > rect.start_row + 1) {
      // Bigger than 1 line - flush existing, emit this
      vterm_screen_flush_damage(screen);
      emit = rect;
    }
    else if(screen->damaged.start_row == -1) {
      // None stored yet
      screen->damaged = rect;
      return;
    }
    else if(rect.start_row == screen->damaged.start_row) {
      // Merge with the stored line
      if(screen->damaged.start_col > rect.start_col)
        screen->damaged.start_col = rect.start_col;
      if(screen->damaged.end_col < rect.end_col)
        screen->damaged.end_col = rect.end_col;
      return;
    }
    else {
      // Emit the currently stored line, store a new one
      emit = screen->damaged;
      screen->damaged = rect;
    }
    break;

  case VTERM_DAMAGE_SCREEN:
  case VTERM_DAMAGE_SCROLL:
    /* Never emit damage event */
    if(screen->damaged.start_row == -1)
      screen->damaged = rect;
    else {
      rect_expand(&screen->damaged, &rect);
    }
    return;

  default:
    DEBUG_LOG("TODO: Maybe merge damage for level %d\n", screen->damage_merge);
    return;
  }

  if(screen->callbacks && screen->callbacks->damage)
    (*screen->callbacks->damage)(emit, screen->cbdata);
}

static void damagescreen(VTermScreen *screen)
{
  VTermRect rect = {
    .start_row = 0,
    .end_row   = screen->rows,
    .start_col = 0,
    .end_col   = screen->cols,
  };

  damagerect(screen, rect);
}

static int putglyph(VTermGlyphInfo *info, VTermPos pos, void *user)
{
  VTermScreen *screen = user;
  ScreenCell *cell = getcell(screen, pos.row, pos.col);

  if(!cell)
    return 0;

  int first = pos.col;
  int end = pos.col + info->width;
  if(end > screen->cols)
    end = screen->cols;
  if(cell->chars[0] == (uint32_t)-1 && first > 0) {
    clearcell(screen, cell - 1);
    first--;
  }
  if(end < screen->cols && cell[end - pos.col].chars[0] == (uint32_t)-1) {
    clearcell(screen, cell + (end - pos.col));
    end++;
  }

  if(!info->combining)
    cell->pen = screen->pen;
  cell->cluster = 0;
  int i;
  for(i = 0; i < VTERM_MAX_CHARS_PER_CELL && info->chars[i]; i++)
    cell->chars[i] = info->chars[i];
  if(i < VTERM_MAX_CHARS_PER_CELL)
    cell->chars[i] = 0;
  else if(info->chars[i] && screen->callbacks && screen->callbacks->store_cluster) {
    size_t count = i + 1;
    while(info->chars[count])
      count++;
    cell->cluster = (*screen->callbacks->store_cluster)(info->chars, count, screen->cbdata);
  }

  cell->pen.protected_cell = info->protected_cell;
  cell->pen.dwl            = info->dwl;
  cell->pen.dhl            = info->dhl;
  for(int col = 1; col < info->width && pos.col + col < screen->cols; col++) {
    ScreenCell *next = cell + col;
    next->chars[0] = (uint32_t)-1;
    next->cluster = 0;
    next->pen = cell->pen;
  }

  VTermRect rect = { pos.row, pos.row + 1, first, end };
  damagerect(screen, rect);

  return 1;
}

static void screen_cell_to_external(const VTermScreen *screen, const ScreenCell *line,
                                    int cols, int col, VTermScreenCell *cell);

static void sb_push_cells(VTermScreen *screen, const ScreenCell *cells, int cols, bool continuation)
{
  for(int col = 0; col < cols; col++)
    screen_cell_to_external(screen, cells, cols, col, screen->sb_buffer + col);
  (*screen->callbacks->sb_pushline)(cols, screen->sb_buffer, continuation, screen->cbdata);
}

static void sb_pushline_from_row(VTermScreen *screen, ScreenCell *buffer, int row, bool continuation)
{
  sb_push_cells(screen, buffer + (size_t)row * screen->cols, screen->cols, continuation);
}

static int moverect_internal(VTermRect dest, VTermRect src, void *user)
{
  VTermScreen *screen = user;

  int cols = src.end_col - src.start_col;
  int downward = src.start_row - dest.start_row;

  int init_row, test_row, inc_row;
  if(downward < 0) {
    init_row = dest.end_row - 1;
    test_row = dest.start_row - 1;
    inc_row  = -1;
  }
  else {
    init_row = dest.start_row;
    test_row = dest.end_row;
    inc_row  = +1;
  }

  int damage_left = dest.end_col;
  int damage_right = dest.start_col;
  for(int row = init_row; row != test_row; row += inc_row) {
    ScreenCell *target = getcell(screen, row, 0);
    ScreenCell *source = getcell(screen, row + downward, 0);
    const bool source_starts_inside = source[src.start_col].chars[0] == (uint32_t)-1;
    const bool source_ends_inside = src.end_col < screen->cols &&
                                    source[src.end_col].chars[0] == (uint32_t)-1;
    const bool target_starts_inside = dest.start_col > 0 &&
                                      target[dest.start_col].chars[0] == (uint32_t)-1;
    const bool target_ends_inside = dest.end_col < screen->cols &&
                                    target[dest.end_col].chars[0] == (uint32_t)-1;

    memmove(target + dest.start_col, source + src.start_col, cols * sizeof(ScreenCell));

    /* ICH/DCH and partial rectangles can clip either half of a wide glyph.
     * Remove the orphan rather than letting the adjacent cell inherit it. */
    if(source_starts_inside) {
      clearcell(screen, target + dest.start_col);
      if(damage_left > dest.start_col)
        damage_left = dest.start_col;
      if(damage_right < dest.start_col + 1)
        damage_right = dest.start_col + 1;
    }
    if(source_ends_inside) {
      clearcell(screen, target + dest.end_col - 1);
      if(damage_left > dest.end_col - 1)
        damage_left = dest.end_col - 1;
      if(damage_right < dest.end_col)
        damage_right = dest.end_col;
    }
    if(target_starts_inside) {
      clearcell(screen, target + dest.start_col - 1);
      if(damage_left > dest.start_col - 1)
        damage_left = dest.start_col - 1;
      if(damage_right < dest.start_col)
        damage_right = dest.start_col;
    }
    if(target_ends_inside) {
      clearcell(screen, target + dest.end_col);
      if(damage_left > dest.end_col)
        damage_left = dest.end_col;
      if(damage_right < dest.end_col + 1)
        damage_right = dest.end_col + 1;
    }
  }
  if(damage_left < damage_right)
    damagerect(screen, (VTermRect){ dest.start_row, dest.end_row, damage_left, damage_right });

  return 1;
}

static int moverect_user(VTermRect dest, VTermRect src, void *user)
{
  VTermScreen *screen = user;

  if(screen->callbacks && screen->callbacks->moverect) {
    if(screen->damage_merge != VTERM_DAMAGE_SCROLL)
      // Avoid an infinite loop
      vterm_screen_flush_damage(screen);

    if((*screen->callbacks->moverect)(dest, src, screen->cbdata))
      return 1;
  }

  damagerect(screen, dest);

  return 1;
}

static int erase_internal(VTermRect rect, int selective, void *user)
{
  VTermScreen *screen = user;

  int damage_left = rect.start_col;
  int damage_right = rect.end_col;
  for(int row = rect.start_row; row < screen->state->rows && row < rect.end_row; row++) {
    const VTermLineInfo *info = vterm_state_get_lineinfo(screen->state, row);
    int first = rect.start_col;
    int end = rect.end_col;
    if(first < end && first > 0 && getcell(screen, row, first)->chars[0] == (uint32_t)-1)
      first--;
    if(first < end && end < screen->cols && getcell(screen, row, end)->chars[0] == (uint32_t)-1)
      end++;
    if(first < damage_left)
      damage_left = first;
    if(end > damage_right)
      damage_right = end;

    for(int col = first; col < end; col++) {
      ScreenCell *cell = getcell(screen, row, col);

      if(selective && cell->pen.protected_cell)
        continue;

      cell->chars[0] = 0;
      cell->cluster = 0;
      cell->pen = (ScreenPen){
        /* Only copy .fg and .bg; leave things like rv in reset state */
        .fg = screen->pen.fg,
        .bg = screen->pen.bg,
      };
      cell->pen.dwl = info->doublewidth;
      cell->pen.dhl = info->doubleheight;
    }
  }
  if(damage_left < rect.start_col || damage_right > rect.end_col)
    damagerect(screen, (VTermRect){ rect.start_row, rect.end_row, damage_left, damage_right });

  return 1;
}

static int erase_user(VTermRect rect, int selective, void *user)
{
  VTermScreen *screen = user;

  damagerect(screen, rect);

  return 1;
}

static int erase(VTermRect rect, int selective, void *user)
{
  erase_internal(rect, selective, user);
  return erase_user(rect, 0, user);
}

static int scrollrect(VTermRect rect, int downward, int rightward, void *user)
{
  VTermScreen *screen = user;

  if(screen->callbacks && screen->callbacks->sb_pushline &&
     downward > 0 && rightward == 0 &&
     rect.start_row == 0 && rect.start_col == 0 && rect.end_col == screen->cols &&
     screen->buffer == screen->buffers[BUFIDX_PRIMARY]) {
    for(int row = 0; row < downward; row++)
      sb_pushline_from_row(screen, screen->buffer, row, screen->state->lineinfo[row].continuation);
  }

  if(screen->damage_merge != VTERM_DAMAGE_SCROLL) {
    vterm_scroll_rect(rect, downward, rightward,
        moverect_internal, erase_internal, screen);

    vterm_screen_flush_damage(screen);

    vterm_scroll_rect(rect, downward, rightward,
        moverect_user, erase_user, screen);

    return 1;
  }

  if(screen->damaged.start_row != -1 &&
     !rect_intersects(&rect, &screen->damaged)) {
    vterm_screen_flush_damage(screen);
  }

  if(screen->pending_scrollrect.start_row == -1) {
    screen->pending_scrollrect = rect;
    screen->pending_scroll_downward  = downward;
    screen->pending_scroll_rightward = rightward;
  }
  else if(rect_equal(&screen->pending_scrollrect, &rect) &&
     ((screen->pending_scroll_downward  == 0 && downward  == 0) ||
      (screen->pending_scroll_rightward == 0 && rightward == 0))) {
    screen->pending_scroll_downward  += downward;
    screen->pending_scroll_rightward += rightward;
  }
  else {
    vterm_screen_flush_damage(screen);

    screen->pending_scrollrect = rect;
    screen->pending_scroll_downward  = downward;
    screen->pending_scroll_rightward = rightward;
  }

  vterm_scroll_rect(rect, downward, rightward,
      moverect_internal, erase_internal, screen);

  if(screen->damaged.start_row == -1)
    return 1;

  if(rect_contains(&rect, &screen->damaged)) {
    /* Scroll region entirely contains the damage; just move it */
    vterm_rect_move(&screen->damaged, -downward, -rightward);
    rect_clip(&screen->damaged, &rect);
  }
  /* There are a number of possible cases here, but lets restrict this to only
   * the common case where we might actually gain some performance by
   * optimising it. Namely, a vertical scroll that neatly cuts the damage
   * region in half.
   */
  else if(rect.start_col <= screen->damaged.start_col &&
          rect.end_col   >= screen->damaged.end_col &&
          rightward == 0) {
    if(screen->damaged.start_row >= rect.start_row &&
       screen->damaged.start_row  < rect.end_row) {
      screen->damaged.start_row -= downward;
      if(screen->damaged.start_row < rect.start_row)
        screen->damaged.start_row = rect.start_row;
      if(screen->damaged.start_row > rect.end_row)
        screen->damaged.start_row = rect.end_row;
    }
    if(screen->damaged.end_row >= rect.start_row &&
       screen->damaged.end_row  < rect.end_row) {
      screen->damaged.end_row -= downward;
      if(screen->damaged.end_row < rect.start_row)
        screen->damaged.end_row = rect.start_row;
      if(screen->damaged.end_row > rect.end_row)
        screen->damaged.end_row = rect.end_row;
    }
  }
  else {
    DEBUG_LOG("TODO: Just flush and redo damaged=" STRFrect " rect=" STRFrect "\n",
        ARGSrect(screen->damaged), ARGSrect(rect));
  }

  return 1;
}

static int movecursor(VTermPos pos, VTermPos oldpos, int visible, void *user)
{
  VTermScreen *screen = user;

  if(screen->callbacks && screen->callbacks->movecursor)
    return (*screen->callbacks->movecursor)(pos, oldpos, visible, screen->cbdata);

  return 0;
}

static int setpenattr(VTermAttr attr, VTermValue *val, void *user)
{
  VTermScreen *screen = user;

  switch(attr) {
  case VTERM_ATTR_BOLD:
    screen->pen.bold = val->boolean;
    return 1;
  case VTERM_ATTR_UNDERLINE:
    screen->pen.underline = val->number;
    return 1;
  case VTERM_ATTR_ITALIC:
    screen->pen.italic = val->boolean;
    return 1;
  case VTERM_ATTR_BLINK:
    screen->pen.blink = val->boolean;
    return 1;
  case VTERM_ATTR_REVERSE:
    screen->pen.reverse = val->boolean;
    return 1;
  case VTERM_ATTR_CONCEAL:
    screen->pen.conceal = val->boolean;
    return 1;
  case VTERM_ATTR_STRIKE:
    screen->pen.strike = val->boolean;
    return 1;
  case VTERM_ATTR_FONT:
    screen->pen.font = val->number;
    return 1;
  case VTERM_ATTR_FOREGROUND:
    screen->pen.fg = val->color;
    return 1;
  case VTERM_ATTR_BACKGROUND:
    screen->pen.bg = val->color;
    return 1;
  case VTERM_ATTR_SMALL:
    screen->pen.small = val->boolean;
    return 1;
  case VTERM_ATTR_BASELINE:
    screen->pen.baseline = val->number;
    return 1;

  case VTERM_N_ATTRS:
    return 0;
  }

  return 0;
}

static int settermprop(VTermProp prop, VTermValue *val, void *user)
{
  VTermScreen *screen = user;

  switch(prop) {
  case VTERM_PROP_ALTSCREEN:
    if(val->boolean && !screen->buffers[BUFIDX_ALTSCREEN])
      return 0;

    screen->buffer = val->boolean ? screen->buffers[BUFIDX_ALTSCREEN] : screen->buffers[BUFIDX_PRIMARY];
    /* only send a damage event on disable; because during enable there's an
     * erase that sends a damage anyway
     */
    if(!val->boolean)
      damagescreen(screen);
    break;
  case VTERM_PROP_REVERSE:
    screen->global_reverse = val->boolean;
    damagescreen(screen);
    break;
  default:
    ; /* ignore */
  }

  if(screen->callbacks && screen->callbacks->settermprop)
    return (*screen->callbacks->settermprop)(prop, val, screen->cbdata);

  return 1;
}

static int bell(void *user)
{
  VTermScreen *screen = user;

  if(screen->callbacks && screen->callbacks->bell)
    return (*screen->callbacks->bell)(screen->cbdata);

  return 0;
}

/* How many cells are non-blank
 * Returns the position of the first blank cell in the trailing blank end */
static int line_popcount(ScreenCell *buffer, int row, int rows, int cols)
{
  int col = cols - 1;
  while(col >= 0 && buffer[row * cols + col].chars[0] == 0)
    col--;
  return col + 1;
}


static void line_from_scrollback(VTermScreen *screen, ScreenCell *line, int cols, int available)
{
  int col = 0;
  for(; col < cols && col < available;) {
    const VTermScreenCell *src = screen->sb_buffer + col;
    ScreenCell *dst = line + col;
    clearcell(screen, dst);
    if(src->chars[0] == (uint32_t)-1) {
      col++;
      continue;
    }

    for(int i = 0; i < VTERM_MAX_CHARS_PER_CELL; i++) {
      dst->chars[i] = src->chars[i];
      if(!src->chars[i])
        break;
    }
    dst->pen.bold      = src->attrs.bold;
    dst->pen.underline = src->attrs.underline;
    dst->pen.italic    = src->attrs.italic;
    dst->pen.blink     = src->attrs.blink;
    dst->pen.reverse   = src->attrs.reverse ^ screen->global_reverse;
    dst->pen.conceal   = src->attrs.conceal;
    dst->pen.strike    = src->attrs.strike;
    dst->pen.font      = src->attrs.font;
    dst->pen.small     = src->attrs.small;
    dst->pen.baseline  = src->attrs.baseline;
    dst->pen.dwl       = src->attrs.dwl;
    dst->pen.dhl       = src->attrs.dhl;
    dst->pen.fg        = src->fg;
    dst->pen.bg        = src->bg;
    dst->pen.uri       = src->uri;
    dst->cluster       = src->cluster;

    if(src->width == 2 && col + 1 < cols && col + 1 < available) {
      (dst + 1)->chars[0] = (uint32_t)-1;
      (dst + 1)->cluster = 0;
      (dst + 1)->pen = dst->pen;
      col++;
    }
    col++;
  }
  for(; col < cols; col++)
    clearcell(screen, line + col);
}

/* Walk the primary screen in logical order. A second pass copies only the
 * visible rows and uses one scratch row for content that goes to scrollback. */
typedef struct {
  VTermScreen *screen;
  ScreenCell *buffer;
  VTermLineInfo *lines;
  ScreenCell *scratch;
  VTermPos old_cursor;
  VTermPos cursor;
  int rows, cols, first, end, top;
  int row, col, trailing_blank;
  bool old_phantom, phantom, occupied;
} PrimaryReflow;

static void finish_reflow_row(PrimaryReflow *flow, VTermLineInfo info)
{
  flow->trailing_blank = flow->occupied ? 0 : flow->trailing_blank + 1;

  if(flow->buffer) {
    ScreenCell *line = NULL;
    if(flow->row < flow->first)
      line = flow->scratch;
    else if(flow->row < flow->end) {
      int row = flow->top + flow->row - flow->first;
      flow->lines[row] = info;
      line = flow->buffer + (size_t)row * flow->cols;
    }
    if(line) {
      for(int col = flow->col; col < flow->cols; col++)
        clearcell(flow->screen, line + col);
      if(flow->row < flow->first)
        sb_push_cells(flow->screen, line, flow->cols, info.continuation);
    }
  }

  flow->row++;
  flow->col = 0;
  flow->occupied = false;
}

static int wide_cell(const ScreenCell *line, int col, int end)
{
  return line[col].chars[0] && line[col].chars[0] != (uint32_t)-1 &&
         col + 1 < end && line[col + 1].chars[0] == (uint32_t)-1;
}

static void walk_primary_reflow(PrimaryReflow *flow, const ScreenCell *old_buffer,
                                const VTermLineInfo *old_lines, int old_rows, int old_cols)
{
  VTermLineInfo info = old_lines[0];
  for(int row = 0; row < old_rows; row++) {
    const ScreenCell *line = old_buffer + (size_t)row * old_cols;
    const bool double_line = old_lines[row].doublewidth || old_lines[row].doubleheight;
    const bool joins_next = row + 1 < old_rows && old_lines[row + 1].continuation &&
                            !double_line && !old_lines[row + 1].doublewidth &&
                            !old_lines[row + 1].doubleheight;
    int old_limit = double_line ? old_cols / 2 : old_cols;
    const int limit = double_line ? flow->cols / 2 : flow->cols;
    if(limit < 1)
      old_limit = 0;
    int used = old_limit;
    if(!joins_next) {
      while(used > 0 && !line[used - 1].chars[0])
        used--;
    }
    else if(used && !line[used - 1].chars[0] && wide_cell(line + old_cols, 0, old_cols)) {
      /* The old line left one cell unused to wrap a wide glyph intact. */
      used--;
    }
    if(flow->old_cursor.row == row && flow->old_cursor.col >= used)
      used = flow->old_cursor.col < old_limit ? flow->old_cursor.col + 1 : old_limit;

    bool mapped = false;
    const int input_end = double_line && used > limit ? limit : used;
    for(int col = 0; col < input_end;) {
      const ScreenCell *cell = line + col;
      const int old_width = 1 + wide_cell(line, col, used);
      const int width = old_width > limit ? 1 : old_width;

      if(flow->col + width > limit) {
        if(double_line)
          break;
        finish_reflow_row(flow, info);
        info = (VTermLineInfo){ .continuation = 1 };
      }

      if(cell->chars[0] != (uint32_t)-1)
        flow->occupied |= cell->chars[0] != 0;
      if(flow->buffer) {
        ScreenCell *dest = NULL;
        if(flow->row < flow->first)
          dest = flow->scratch;
        else if(flow->row < flow->end) {
          int target_row = flow->top + flow->row - flow->first;
          dest = flow->buffer + (size_t)target_row * flow->cols;
        }
        if(dest) {
          if(cell->chars[0] == (uint32_t)-1)
            clearcell(flow->screen, dest + flow->col);
          else {
            dest[flow->col] = *cell;
            if(width == 2)
              dest[flow->col + 1] = cell[1];
          }
        }
      }

      if(flow->old_cursor.row == row && flow->old_cursor.col >= col &&
         flow->old_cursor.col < col + old_width) {
        mapped = true;
        flow->cursor = (VTermPos){ flow->row, flow->col };
        if(flow->old_phantom) {
          flow->phantom = flow->col + width == limit;
          if(!flow->phantom)
            flow->cursor.col += width;
        }
      }

      flow->col += width;
      col += old_width;
    }

    if(flow->old_cursor.row == row && !mapped)
      flow->cursor = (VTermPos){ flow->row, limit > 0 ? limit - 1 : 0 };

    if(!joins_next) {
      finish_reflow_row(flow, info);
      if(row + 1 < old_rows)
        info = old_lines[row + 1];
    }
  }
}

static void resize_primary_reflow(VTermScreen *screen, int rows, int cols,
                                  bool active, VTermStateFields *fields)
{
  ScreenCell *old_buffer = screen->buffers[BUFIDX_PRIMARY];
  VTermLineInfo *old_lines = fields->lineinfos[BUFIDX_PRIMARY];
  ScreenCell *buffer = vterm_allocator_malloc(screen->vt, sizeof(ScreenCell) * (size_t)rows * cols);
  VTermLineInfo *lines = vterm_allocator_malloc(screen->vt, sizeof(*lines) * rows);

  PrimaryReflow count = {
    .screen = screen,
    .old_cursor = active ? fields->pos : screen->state->saved.pos,
    .old_phantom = active && screen->state->at_phantom,
    .cols = cols,
  };
  walk_primary_reflow(&count, old_buffer, old_lines, screen->rows, screen->cols);

  /* Use blank rows below the cursor before displacing content above it. */
  int end = count.row;
  if(end > rows) {
    int spare = count.trailing_blank;
    if(spare > end - count.cursor.row - 1)
      spare = end - count.cursor.row - 1;
    if(spare > end - rows)
      spare = end - rows;
    end -= spare;
  }
  int first = end > rows ? end - rows : 0;
  int shown = end - first;
  int top = rows - shown;

  /* A UI with persistent history may already have reflowed it to the new
   * width. Request that width so these rows can be copied without clipping. */
  int backfilled = 0;
  if(screen->callbacks && screen->callbacks->sb_popline) {
    while(backfilled < top) {
      bool continuation = false;
      if(!(*screen->callbacks->sb_popline)(cols, screen->sb_buffer, &continuation, screen->cbdata))
        break;
      int row = top - backfilled - 1;
      line_from_scrollback(screen, buffer + (size_t)row * cols, cols, cols);
      lines[row] = (VTermLineInfo){
        .doublewidth = screen->sb_buffer[0].attrs.dwl,
        .doubleheight = screen->sb_buffer[0].attrs.dhl,
        .continuation = continuation,
      };
      backfilled++;
    }
  }

  /* Overflow is emitted before any visible row is written, so reuse room
   * for the first visible row instead of allocating another buffer. */
  ScreenCell *scratch = first && screen->callbacks && screen->callbacks->sb_pushline
      ? buffer : NULL;

  PrimaryReflow copy = {
    .screen = screen, .buffer = buffer, .lines = lines, .scratch = scratch,
    .old_cursor = count.old_cursor, .old_phantom = count.old_phantom,
    .cols = cols, .first = first, .end = end, .top = top,
  };
  walk_primary_reflow(&copy, old_buffer, old_lines, screen->rows, screen->cols);

  int vacant = top - backfilled;
  if(vacant) {
    memmove(buffer, buffer + (size_t)vacant * cols, (size_t)(rows - vacant) * cols * sizeof(*buffer));
    memmove(lines, lines + vacant, (size_t)(rows - vacant) * sizeof(*lines));
    for(int row = rows - vacant; row < rows; row++) {
      lines[row] = (VTermLineInfo){ 0 };
      for(int col = 0; col < cols; col++)
        clearcell(screen, buffer + (size_t)row * cols + col);
    }
  }

  VTermPos cursor = count.cursor;
  if(cursor.row < first) {
    cursor.row = first;
    cursor.col = 0;
    count.phantom = false;
  }
  cursor.row = backfilled + cursor.row - first;
  if(active) {
    fields->pos = cursor;
    fields->reflowed_cursor = true;
    screen->state->at_phantom = count.phantom;
    /* A subsequent chunk cannot recombine at its pre-resize coordinates. */
    screen->state->combine_pos = (VTermPos){ -1, -1 };
  }
  else
    screen->state->saved.pos = cursor;

  vterm_allocator_free(screen->vt, old_buffer);
  vterm_allocator_free(screen->vt, old_lines);
  screen->buffers[BUFIDX_PRIMARY] = buffer;
  fields->lineinfos[BUFIDX_PRIMARY] = lines;
}


static void resize_buffer(VTermScreen *screen, int bufidx, int new_rows, int new_cols, bool active, VTermStateFields *statefields)
{
  int old_rows = screen->rows;
  int old_cols = screen->cols;

  ScreenCell *old_buffer = screen->buffers[bufidx];
  VTermLineInfo *old_lineinfo = statefields->lineinfos[bufidx];

  ScreenCell *new_buffer = vterm_allocator_malloc(screen->vt, sizeof(ScreenCell) * new_rows * new_cols);
  VTermLineInfo *new_lineinfo = vterm_allocator_malloc(screen->vt, sizeof(new_lineinfo[0]) * new_rows);

  int old_row = old_rows - 1;
  int new_row = new_rows - 1;

  VTermPos old_cursor = statefields->pos;
  VTermPos new_cursor = { -1, -1 };

#ifdef DEBUG_REFLOW
  fprintf(stderr, "Resizing from %dx%d to %dx%d; cursor was at (%d,%d)\n",
      old_cols, old_rows, new_cols, new_rows, old_cursor.col, old_cursor.row);
#endif

  /* Keep track of the final row that is knonw to be blank, so we know what
   * spare space we have for scrolling into
   */
  int final_blank_row = new_rows;

  while(old_row >= 0) {
    int old_row_end = old_row;
    int old_row_start = old_row;
    int width = line_popcount(old_buffer, old_row, old_rows, old_cols);

    if(final_blank_row == (new_row + 1) && width == 0)
      final_blank_row = new_row;

    int new_row_start = new_row;
    int new_row_end = new_row;

    old_row = old_row_start;
    int old_col = 0;

    int spare_rows = new_rows - final_blank_row;

    if(new_row_start < 0 && /* we'd fall off the top */
        spare_rows >= 0 && /* we actually have spare rows */
        (!active || new_cursor.row == -1 || (new_cursor.row - new_row_start) < new_rows))
    {
      /* Attempt to scroll content down into the blank rows at the bottom to
       * make it fit
       */
      int downwards = -new_row_start;
      if(downwards > spare_rows)
        downwards = spare_rows;
      int rowcount = new_rows - downwards;

#ifdef DEBUG_REFLOW
      fprintf(stderr, "  scroll %d rows +%d downwards\n", rowcount, downwards);
#endif

      memmove(&new_buffer[downwards * new_cols], &new_buffer[0],   rowcount * new_cols * sizeof(ScreenCell));
      memmove(&new_lineinfo[downwards],          &new_lineinfo[0], rowcount            * sizeof(new_lineinfo[0]));

      new_row += downwards;
      new_row_start += downwards;
      new_row_end += downwards;

      if(new_cursor.row >= 0)
        new_cursor.row += downwards;

      final_blank_row += downwards;
    }

#ifdef DEBUG_REFLOW
    fprintf(stderr, "  rows [%d..%d] <- [%d..%d] width=%d\n",
        new_row_start, new_row_end, old_row_start, old_row_end, width);
#endif

    if(new_row_start < 0) {
      if(old_row_start <= old_cursor.row && old_cursor.row < old_row_end) {
        new_cursor.row = 0;
        new_cursor.col = old_cursor.col;
        if(new_cursor.col >= new_cols)
          new_cursor.col = new_cols-1;
      }
      break;
    }

    for(new_row = new_row_start, old_row = old_row_start; new_row <= new_row_end; new_row++) {
      int count = width >= new_cols ? new_cols : width;
      width -= count;

      int new_col = 0;

      while(count) {
        /* TODO: This could surely be done a lot faster by memcpy()'ing the entire range */
        new_buffer[new_row * new_cols + new_col] = old_buffer[old_row * old_cols + old_col];

        if(old_cursor.row == old_row && old_cursor.col == old_col)
          new_cursor.row = new_row, new_cursor.col = new_col;

        old_col++;
        if(old_col == old_cols) {
          old_row++;

          new_col++;
          break;
        }

        new_col++;
        count--;
      }

      if(old_cursor.row == old_row && old_cursor.col >= old_col) {
        new_cursor.row = new_row, new_cursor.col = (old_cursor.col - old_col + new_col);
        if(new_cursor.col >= new_cols)
          new_cursor.col = new_cols-1;
      }

      while(new_col < new_cols) {
        clearcell(screen, &new_buffer[new_row * new_cols + new_col]);
        new_col++;
      }

      new_lineinfo[new_row] = old_lineinfo[old_row_start];
    }

    old_row = old_row_start - 1;
    new_row = new_row_start - 1;
  }

  if(old_cursor.row <= old_row) {
    /* cursor would have moved entirely off the top of the screen; lets just
     * bring it within range */
    new_cursor.row = 0, new_cursor.col = old_cursor.col;
    if(new_cursor.col >= new_cols)
      new_cursor.col = new_cols-1;
  }

  /* We really expect the cursor position to be set by now */
  if(active && (new_cursor.row == -1 || new_cursor.col == -1)) {
    fprintf(stderr, "screen_resize failed to update cursor position\n");
    abort();
  }

  if(old_row >= 0 && bufidx == BUFIDX_PRIMARY) {
    /* Push spare lines to scrollback buffer */
    if(screen->callbacks && screen->callbacks->sb_pushline)
      for(int row = 0; row <= old_row; row++)
        sb_pushline_from_row(screen, old_buffer, row, old_lineinfo[row].continuation);
    if(active)
      statefields->pos.row -= (old_row + 1);
  }
  if(new_row >= 0 && bufidx == BUFIDX_PRIMARY &&
      screen->callbacks && screen->callbacks->sb_popline) {
    /* Try to backfill rows by popping scrollback buffer */
    while(new_row >= 0) {
      bool continuation = false;
      if(!(screen->callbacks->sb_popline(new_cols, screen->sb_buffer, &continuation, screen->cbdata)))
        break;
      new_lineinfo[new_row] = (VTermLineInfo){
        .doublewidth = screen->sb_buffer[0].attrs.dwl,
        .doubleheight = screen->sb_buffer[0].attrs.dhl,
        .continuation = continuation,
      };

      line_from_scrollback(screen, new_buffer + (size_t)new_row * new_cols, new_cols, new_cols);
      new_row--;

      if(active)
        statefields->pos.row++;
    }
  }
  if(new_row >= 0) {
    /* Scroll new rows back up to the top and fill in blanks at the bottom */
    int moverows = new_rows - new_row - 1;
    memmove(&new_buffer[0], &new_buffer[(new_row + 1) * new_cols], moverows * new_cols * sizeof(ScreenCell));
    memmove(&new_lineinfo[0], &new_lineinfo[new_row + 1], moverows * sizeof(new_lineinfo[0]));

    new_cursor.row -= (new_row + 1);

    for(new_row = moverows; new_row < new_rows; new_row++) {
      for(int col = 0; col < new_cols; col++)
        clearcell(screen, &new_buffer[new_row * new_cols + col]);
      new_lineinfo[new_row] = (VTermLineInfo){ 0 };
    }
  }

  vterm_allocator_free(screen->vt, old_buffer);
  screen->buffers[bufidx] = new_buffer;

  vterm_allocator_free(screen->vt, old_lineinfo);
  statefields->lineinfos[bufidx] = new_lineinfo;

  if(active)
    statefields->pos = new_cursor;

  return;
}

static int resize(int new_rows, int new_cols, VTermStateFields *fields, void *user)
{
  VTermScreen *screen = user;

  int altscreen_active = (screen->buffers[BUFIDX_ALTSCREEN] && screen->buffer == screen->buffers[BUFIDX_ALTSCREEN]);

  int old_rows = screen->rows;
  int old_cols = screen->cols;

  if(new_cols > old_cols) {
    /* Ensure that ->sb_buffer is large enough for a new or and old row */
    if(screen->sb_buffer)
      vterm_allocator_free(screen->vt, screen->sb_buffer);

    screen->sb_buffer = vterm_allocator_malloc(screen->vt, sizeof(VTermScreenCell) * new_cols);
  }

  if(screen->reflow && new_cols != old_cols)
    resize_primary_reflow(screen, new_rows, new_cols, !altscreen_active, fields);
  else
    resize_buffer(screen, 0, new_rows, new_cols, !altscreen_active, fields);
  if(screen->buffers[BUFIDX_ALTSCREEN])
    resize_buffer(screen, 1, new_rows, new_cols, altscreen_active, fields);
  else if(new_rows != old_rows) {
    /* We don't need a full resize of the altscreen because it isn't enabled
     * but we should at least keep the lineinfo the right size */
    vterm_allocator_free(screen->vt, fields->lineinfos[BUFIDX_ALTSCREEN]);

    VTermLineInfo *new_lineinfo = vterm_allocator_malloc(screen->vt, sizeof(new_lineinfo[0]) * new_rows);
    for(int row = 0; row < new_rows; row++)
      new_lineinfo[row] = (VTermLineInfo){ 0 };

    fields->lineinfos[BUFIDX_ALTSCREEN] = new_lineinfo;
  }

  screen->buffer = altscreen_active ? screen->buffers[BUFIDX_ALTSCREEN] : screen->buffers[BUFIDX_PRIMARY];

  screen->rows = new_rows;
  screen->cols = new_cols;

  if(new_cols <= old_cols) {
    if(screen->sb_buffer)
      vterm_allocator_free(screen->vt, screen->sb_buffer);

    screen->sb_buffer = vterm_allocator_malloc(screen->vt, sizeof(VTermScreenCell) * new_cols);
  }

  /* TODO: Maaaaybe we can optimise this if there's no reflow happening */
  damagescreen(screen);

  if(screen->callbacks && screen->callbacks->resize)
    return (*screen->callbacks->resize)(new_rows, new_cols, screen->cbdata);

  return 1;
}

static int setlineinfo(int row, const VTermLineInfo *newinfo, const VTermLineInfo *oldinfo, void *user)
{
  VTermScreen *screen = user;

  if(newinfo->doublewidth != oldinfo->doublewidth ||
     newinfo->doubleheight != oldinfo->doubleheight) {
    for(int col = 0; col < screen->cols; col++) {
      ScreenCell *cell = getcell(screen, row, col);
      cell->pen.dwl = newinfo->doublewidth;
      cell->pen.dhl = newinfo->doubleheight;
    }

    VTermRect rect = {
      .start_row = row,
      .end_row   = row + 1,
      .start_col = 0,
      .end_col   = newinfo->doublewidth ? screen->cols / 2 : screen->cols,
    };
    damagerect(screen, rect);

    if(newinfo->doublewidth) {
      rect.start_col = screen->cols / 2;
      rect.end_col   = screen->cols;

      erase_internal(rect, 0, user);
    }
  }

  return 1;
}

static int sb_clear(void *user) {
  VTermScreen *screen = user;

  if(screen->callbacks && screen->callbacks->sb_clear)
    if((*screen->callbacks->sb_clear)(screen->cbdata))
      return 1;

  return 0;
}

static int initpen(void *user)
{
  VTermScreen *screen = user;
  screen->pen.uri = 0;
  return 1;
}

static VTermStateCallbacks state_cbs = {
  .initpen     = &initpen,
  .putglyph    = &putglyph,
  .movecursor  = &movecursor,
  .scrollrect  = &scrollrect,
  .erase       = &erase,
  .setpenattr  = &setpenattr,
  .settermprop = &settermprop,
  .bell        = &bell,
  .resize      = &resize,
  .setlineinfo = &setlineinfo,
  .sb_clear    = &sb_clear,
};

static VTermScreen *screen_new(VTerm *vt)
{
  VTermState *state = vterm_obtain_state(vt);
  if(!state)
    return NULL;

  VTermScreen *screen = vterm_allocator_malloc(vt, sizeof(VTermScreen));
  int rows, cols;

  vterm_get_size(vt, &rows, &cols);

  screen->vt = vt;
  screen->state = state;

  screen->damage_merge = VTERM_DAMAGE_CELL;
  screen->damaged.start_row = -1;
  screen->pending_scrollrect.start_row = -1;

  screen->rows = rows;
  screen->cols = cols;

  screen->global_reverse = false;
  screen->reflow = false;

  screen->callbacks = NULL;
  screen->cbdata    = NULL;

  screen->buffers[BUFIDX_PRIMARY] = alloc_buffer(screen, rows, cols);

  screen->buffer = screen->buffers[BUFIDX_PRIMARY];

  screen->sb_buffer = vterm_allocator_malloc(screen->vt, sizeof(VTermScreenCell) * cols);

  vterm_state_set_callbacks(screen->state, &state_cbs, screen);

  return screen;
}

INTERNAL void vterm_screen_free(VTermScreen *screen)
{
  vterm_allocator_free(screen->vt, screen->buffers[BUFIDX_PRIMARY]);
  if(screen->buffers[BUFIDX_ALTSCREEN])
    vterm_allocator_free(screen->vt, screen->buffers[BUFIDX_ALTSCREEN]);

  vterm_allocator_free(screen->vt, screen->sb_buffer);

  vterm_allocator_free(screen->vt, screen);
}

void vterm_screen_reset(VTermScreen *screen, int hard)
{
  screen->damaged.start_row = -1;
  screen->pending_scrollrect.start_row = -1;
  vterm_state_reset(screen->state, hard);
  vterm_screen_flush_damage(screen);
}

static size_t _get_chars(const VTermScreen *screen, const int utf8, void *buffer, size_t len, const VTermRect rect)
{
  size_t outpos = 0;
  int padding = 0;

#define PUT(c)                                             \
  if(utf8) {                                               \
    size_t thislen = utf8_seqlen(c);                       \
    if(buffer && outpos + thislen <= len)                  \
      outpos += fill_utf8((c), (char *)buffer + outpos);   \
    else                                                   \
      outpos += thislen;                                   \
  }                                                        \
  else {                                                   \
    if(buffer && outpos + 1 <= len)                        \
      ((uint32_t*)buffer)[outpos++] = (c);                 \
    else                                                   \
      outpos++;                                            \
  }

  for(int row = rect.start_row; row < rect.end_row; row++) {
    for(int col = rect.start_col; col < rect.end_col; col++) {
      ScreenCell *cell = getcell(screen, row, col);

      if(cell->chars[0] == 0)
        // Erased cell, might need a space
        padding++;
      else if(cell->chars[0] == (uint32_t)-1)
        // Gap behind a double-width char, do nothing
        ;
      else {
        while(padding) {
          PUT(UNICODE_SPACE);
          padding--;
        }
        for(int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell->chars[i]; i++) {
          PUT(cell->chars[i]);
        }
      }
    }

    if(row < rect.end_row - 1) {
      PUT(UNICODE_LINEFEED);
      padding = 0;
    }
  }

  return outpos;
}

size_t vterm_screen_get_chars(const VTermScreen *screen, uint32_t *chars, size_t len, const VTermRect rect)
{
  return _get_chars(screen, 0, chars, len, rect);
}

size_t vterm_screen_get_text(const VTermScreen *screen, char *str, size_t len, const VTermRect rect)
{
  return _get_chars(screen, 1, str, len, rect);
}

/* Copy internal to external representation of a screen cell */
static void screen_cell_to_external(const VTermScreen *screen, const ScreenCell *line,
                                    int cols, int col, VTermScreenCell *cell)
{
  const ScreenCell *intcell = line + col;
  for(int i = 0; i < VTERM_MAX_CHARS_PER_CELL; i++) {
    cell->chars[i] = intcell->chars[i];
    if(!intcell->chars[i])
      break;
  }

  cell->attrs.bold      = intcell->pen.bold;
  cell->attrs.underline = intcell->pen.underline;
  cell->attrs.italic    = intcell->pen.italic;
  cell->attrs.blink     = intcell->pen.blink;
  cell->attrs.reverse   = intcell->pen.reverse ^ screen->global_reverse;
  cell->attrs.conceal   = intcell->pen.conceal;
  cell->attrs.strike    = intcell->pen.strike;
  cell->attrs.font      = intcell->pen.font;
  cell->attrs.small     = intcell->pen.small;
  cell->attrs.baseline  = intcell->pen.baseline;

  cell->attrs.dwl = intcell->pen.dwl;
  cell->attrs.dhl = intcell->pen.dhl;

  cell->fg = intcell->pen.fg;
  cell->bg = intcell->pen.bg;
  cell->uri = intcell->pen.uri;
  cell->cluster = intcell->cluster;

  cell->width = col + 1 < cols && line[col + 1].chars[0] == (uint32_t)-1 ? 2 : 1;
}

int vterm_screen_get_cell(const VTermScreen *screen, VTermPos pos, VTermScreenCell *cell)
{
  const ScreenCell *intcell = getcell(screen, pos.row, pos.col);
  if(!intcell)
    return 0;
  screen_cell_to_external(screen, intcell - pos.col, screen->cols, pos.col, cell);
  return 1;
}

int vterm_screen_is_eol(const VTermScreen *screen, VTermPos pos)
{
  /* This cell is EOL if this and every cell to the right is black */
  for(; pos.col < screen->cols; pos.col++) {
    ScreenCell *cell = getcell(screen, pos.row, pos.col);
    if(cell->chars[0] != 0)
      return 0;
  }

  return 1;
}

VTermScreen *vterm_obtain_screen(VTerm *vt)
{
  if(vt->screen)
    return vt->screen;

  VTermScreen *screen = screen_new(vt);
  vt->screen = screen;

  return screen;
}


int vterm_screen_copy_state(VTermScreen *dest, const VTermScreen *source)
{
  if(!dest || !source || dest == source || dest->rows != source->rows ||
     dest->cols != source->cols ||
     (dest->buffers[BUFIDX_ALTSCREEN] == NULL) != (source->buffers[BUFIDX_ALTSCREEN] == NULL))
    return 0;

  VTermState *to = dest->state;
  const VTermState *from = source->state;
  if(to->selection.callbacks || from->selection.callbacks)
    return 0;

  uint32_t *combine = to->combine_chars;
  size_t combine_capacity = to->combine_chars_size;
  if(combine_capacity < from->combine_chars_size) {
    combine_capacity = from->combine_chars_size;
    combine = vterm_allocator_malloc(dest->vt, combine_capacity * sizeof(*combine));
    if(!combine)
      return 0;
  }

  VTermState copy = *from;
  copy.vt = dest->vt;
  copy.callbacks = to->callbacks;
  copy.cbdata = to->cbdata;
  copy.fallbacks = to->fallbacks;
  copy.fbdata = to->fbdata;
  copy.selection = to->selection;
  copy.tabstops = to->tabstops;
  copy.combine_chars = combine;
  copy.combine_chars_size = combine_capacity;
  copy.lineinfos[0] = to->lineinfos[0];
  copy.lineinfos[1] = to->lineinfos[1];
  copy.lineinfo = copy.lineinfos[from->mode.alt_screen ? BUFIDX_ALTSCREEN : BUFIDX_PRIMARY];

  memcpy(copy.tabstops, from->tabstops, (dest->cols + 7) / 8);
  memcpy(copy.combine_chars, from->combine_chars, from->combine_chars_size * sizeof(*combine));
  for(int i = BUFIDX_PRIMARY; i <= BUFIDX_ALTSCREEN; i++) {
    if(dest->buffers[i])
      memcpy(dest->buffers[i], source->buffers[i],
             sizeof(ScreenCell) * (size_t)dest->rows * dest->cols);
    memcpy(copy.lineinfos[i], from->lineinfos[i], sizeof(VTermLineInfo) * dest->rows);
  }
  if(combine != to->combine_chars)
    vterm_allocator_free(dest->vt, to->combine_chars);
  *to = copy;

  const VTermParserCallbacks *parser_callbacks = dest->vt->parser.callbacks;
  void *parser_data = dest->vt->parser.cbdata;
  dest->vt->parser = source->vt->parser;
  dest->vt->parser.callbacks = parser_callbacks;
  dest->vt->parser.cbdata = parser_data;
  dest->vt->mode = source->vt->mode;

  dest->buffer = dest->buffers[from->mode.alt_screen ? BUFIDX_ALTSCREEN : BUFIDX_PRIMARY];
  dest->global_reverse = source->global_reverse;
  dest->reflow = source->reflow;
  dest->pen = source->pen;
  dest->damaged.start_row = -1;
  dest->pending_scrollrect.start_row = -1;
  return 1;
}

void vterm_screen_set_uri(VTermScreen *screen, uint32_t uri)
{
  screen->pen.uri = uri;
}

void vterm_screen_visit_ids(const VTermScreen *screen,
                           void (*visit)(uint32_t, uint32_t, void *), void *user)
{
  if(screen->pen.uri)
    (*visit)(screen->pen.uri, 0, user);

  for(int i = BUFIDX_PRIMARY; i <= BUFIDX_ALTSCREEN; i++) {
    const ScreenCell *buffer = screen->buffers[i];
    if(!buffer)
      continue;

    const size_t count = (size_t)screen->rows * screen->cols;
    for(size_t cell = 0; cell < count; cell++) {
      const uint32_t uri = buffer[cell].pen.uri;
      const uint32_t cluster = buffer[cell].cluster;
      if(uri || cluster)
        (*visit)(uri, cluster, user);
    }
  }
}

void vterm_screen_enable_reflow(VTermScreen *screen, bool reflow)
{
  screen->reflow = reflow;
}

#undef vterm_screen_set_reflow
void vterm_screen_set_reflow(VTermScreen *screen, bool reflow)
{
  vterm_screen_enable_reflow(screen, reflow);
}

void vterm_screen_enable_altscreen(VTermScreen *screen, int altscreen)
{
  if(!screen->buffers[BUFIDX_ALTSCREEN] && altscreen) {
    int rows, cols;
    vterm_get_size(screen->vt, &rows, &cols);

    screen->buffers[BUFIDX_ALTSCREEN] = alloc_buffer(screen, rows, cols);
  }
}

void vterm_screen_set_callbacks(VTermScreen *screen, const VTermScreenCallbacks *callbacks, void *user)
{
  screen->callbacks = callbacks;
  screen->cbdata = user;
}

void *vterm_screen_get_cbdata(VTermScreen *screen)
{
  return screen->cbdata;
}

void vterm_screen_set_unrecognised_fallbacks(VTermScreen *screen, const VTermStateFallbacks *fallbacks, void *user)
{
  vterm_state_set_unrecognised_fallbacks(screen->state, fallbacks, user);
}

void *vterm_screen_get_unrecognised_fbdata(VTermScreen *screen)
{
  return vterm_state_get_unrecognised_fbdata(screen->state);
}

void vterm_screen_flush_damage(VTermScreen *screen)
{
  if(screen->pending_scrollrect.start_row != -1) {
    vterm_scroll_rect(screen->pending_scrollrect, screen->pending_scroll_downward, screen->pending_scroll_rightward,
        moverect_user, erase_user, screen);

    screen->pending_scrollrect.start_row = -1;
  }

  if(screen->damaged.start_row != -1) {
    if(screen->callbacks && screen->callbacks->damage)
      (*screen->callbacks->damage)(screen->damaged, screen->cbdata);

    screen->damaged.start_row = -1;
  }
}

void vterm_screen_set_damage_merge(VTermScreen *screen, VTermDamageSize size)
{
  vterm_screen_flush_damage(screen);
  screen->damage_merge = size;
}

static int attrs_differ(VTermAttrMask attrs, ScreenCell *a, ScreenCell *b)
{
  if((attrs & VTERM_ATTR_BOLD_MASK)       && (a->pen.bold != b->pen.bold))
    return 1;
  if((attrs & VTERM_ATTR_UNDERLINE_MASK)  && (a->pen.underline != b->pen.underline))
    return 1;
  if((attrs & VTERM_ATTR_ITALIC_MASK)     && (a->pen.italic != b->pen.italic))
    return 1;
  if((attrs & VTERM_ATTR_BLINK_MASK)      && (a->pen.blink != b->pen.blink))
    return 1;
  if((attrs & VTERM_ATTR_REVERSE_MASK)    && (a->pen.reverse != b->pen.reverse))
    return 1;
  if((attrs & VTERM_ATTR_CONCEAL_MASK)    && (a->pen.conceal != b->pen.conceal))
    return 1;
  if((attrs & VTERM_ATTR_STRIKE_MASK)     && (a->pen.strike != b->pen.strike))
    return 1;
  if((attrs & VTERM_ATTR_FONT_MASK)       && (a->pen.font != b->pen.font))
    return 1;
  if((attrs & VTERM_ATTR_FOREGROUND_MASK) && !vterm_color_is_equal(&a->pen.fg, &b->pen.fg))
    return 1;
  if((attrs & VTERM_ATTR_BACKGROUND_MASK) && !vterm_color_is_equal(&a->pen.bg, &b->pen.bg))
    return 1;
  if((attrs & VTERM_ATTR_SMALL_MASK)    && (a->pen.small != b->pen.small))
    return 1;
  if((attrs & VTERM_ATTR_BASELINE_MASK)    && (a->pen.baseline != b->pen.baseline))
    return 1;

  return 0;
}

int vterm_screen_get_attrs_extent(const VTermScreen *screen, VTermRect *extent, VTermPos pos, VTermAttrMask attrs)
{
  ScreenCell *target = getcell(screen, pos.row, pos.col);

  // TODO: bounds check
  extent->start_row = pos.row;
  extent->end_row   = pos.row + 1;

  if(extent->start_col < 0)
    extent->start_col = 0;
  if(extent->end_col < 0)
    extent->end_col = screen->cols;

  int col;

  for(col = pos.col - 1; col >= extent->start_col; col--)
    if(attrs_differ(attrs, target, getcell(screen, pos.row, col)))
      break;
  extent->start_col = col + 1;

  for(col = pos.col + 1; col < extent->end_col; col++)
    if(attrs_differ(attrs, target, getcell(screen, pos.row, col)))
      break;
  extent->end_col = col - 1;

  return 1;
}

void vterm_screen_convert_color_to_rgb(const VTermScreen *screen, VTermColor *col)
{
  vterm_state_convert_color_to_rgb(screen->state, col);
}

static void reset_default_colours(VTermScreen *screen, ScreenCell *buffer)
{
  for(int row = 0; row <= screen->rows - 1; row++)
    for(int col = 0; col <= screen->cols - 1; col++) {
      ScreenCell *cell = &buffer[row * screen->cols + col];
      if(VTERM_COLOR_IS_DEFAULT_FG(&cell->pen.fg))
        cell->pen.fg = screen->pen.fg;
      if(VTERM_COLOR_IS_DEFAULT_BG(&cell->pen.bg))
        cell->pen.bg = screen->pen.bg;
    }
}

void vterm_screen_set_default_colors(VTermScreen *screen, const VTermColor *default_fg, const VTermColor *default_bg)
{
  vterm_state_set_default_colors(screen->state, default_fg, default_bg);

  if(default_fg && VTERM_COLOR_IS_DEFAULT_FG(&screen->pen.fg)) {
    screen->pen.fg = *default_fg;
    screen->pen.fg.type = (screen->pen.fg.type & ~VTERM_COLOR_DEFAULT_MASK)
                        | VTERM_COLOR_DEFAULT_FG;
  }

  if(default_bg && VTERM_COLOR_IS_DEFAULT_BG(&screen->pen.bg)) {
    screen->pen.bg = *default_bg;
    screen->pen.bg.type = (screen->pen.bg.type & ~VTERM_COLOR_DEFAULT_MASK)
                        | VTERM_COLOR_DEFAULT_BG;
  }

  reset_default_colours(screen, screen->buffers[0]);
  if(screen->buffers[1])
    reset_default_colours(screen, screen->buffers[1]);
}
