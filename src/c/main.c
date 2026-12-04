// Selbershelf for Pebble: start the book played most recently, pause it, skip ahead and back.
//
// The watch only sends commands and shows what the phone says is playing. The phone side is
// android/app/src/main/java/com/audiobookshelf/app/pebble/. The command and state numbers below must match
// PebbleProtocol.kt there, and the message keys must match "messageKeys" in package.json.
//
//   Up: skip back      Select: play / pause (starts the most recent book if nothing is loaded)      Down: skip ahead
//   Hold Up: volume up      Hold Down: volume down (repeats while held, the arrow turns into + or -)
//   Hold Select: the menu (Books, Playback speed, Volume boost, Chapter: Next and Previous; Up and Down move, Select opens, Back leaves).
//   Playback speed: Up and Down change it by 0.1.
//   The screen also shows the chapter and the place in the book, and updates when the phone's player changes by itself.

#include <pebble.h>
#include "send_queue.h"
#include "send_retry.h"

// Commands to the phone
#define CMD_HELLO 0
#define CMD_PLAY_PAUSE 1
#define CMD_SKIP_FORWARD 2
#define CMD_SKIP_BACK 3
#define CMD_VOLUME_UP 4
#define CMD_VOLUME_DOWN 5
#define CMD_SPEED_UP 6
#define CMD_SPEED_DOWN 7
#define CMD_BROWSE 8
#define CMD_START_BOOK 9
#define CMD_CHAPTER_NEXT 10
#define CMD_CHAPTER_PREV 11
#define CMD_BOOST_UP 12
#define CMD_BOOST_DOWN 13

// Lists the phone sends (book choice)
#define LEVEL_SHELVES 0
#define LEVEL_BOOKS 1
#define LEVEL_FORMATS 2
#define FORMAT_ASK 255
#define MAX_ROWS 30                // the phone sends at most this many rows of a list
#define LABEL_LEN 36
#define LIST_ANSWER_MS 20000       // the server can take a while to answer with the shelves

// What the phone tells us
#define STATE_NOTHING_TO_PLAY 0
#define STATE_PAUSED 1
#define STATE_PLAYING 2
#define STATE_LOADING 3
#define STATE_ERROR 4

#define ANSWER_TIMEOUT_MS 4000
#define PLAYING_POLL_MS 5000       // while Playing, the watch asks the phone for its status this often
#define POLL_RETRY_MS 1000         // after one missed status answer, ask again this soon
#define LONG_PRESS_MS 500          // a button held this long changes the volume instead of skipping
#define VOLUME_REPEAT_MS 400       // while it stays held, one more step this often
#define SPINNER_FRAMES 8
#define SPINNER_MS 90              // the spinner turns one step this often while a book is starting
#define START_ANSWER_MS 15000     // the server can take a few seconds to answer when a book is started
#define START_WAIT_MS 50000        // longest the spinner stays up after the phone says it is starting
#define SPEED_REPEAT_MS 250        // holding Up or Down in the speed screen steps this often
#define MAX_TITLE 64
#define MAX_CHAPTER 72

// "1.0.0.42" (debug) or "1.0.0" (release): set by wscript from package.json and .build-counter
#ifndef SELBERSHELF_VERSION_LABEL
#define SELBERSHELF_VERSION_LABEL "dev"
#endif

static Window *s_window;
static ActionBarLayer *s_action_bar;
static TextLayer *s_status_layer;
static TextLayer *s_clock_layer;
static TextLayer *s_title_layer;
static TextLayer *s_chapter_layer;
static TextLayer *s_time_layer;
static Layer *s_progress_layer;
static Layer *s_chapter_progress_layer;
static GBitmap *s_icon_play;
static GBitmap *s_icon_pause;
static GBitmap *s_icon_back;
static GBitmap *s_icon_forward;
static GBitmap *s_icon_plus;
static GBitmap *s_icon_minus;
static AppTimer *s_answer_timer;
static AppTimer *s_poll_timer;     // while Playing: asks the phone for its status (see playing_poll)
static int s_poll_misses;
static AppTimer *s_volume_timer;
static AppTimer *s_spinner_timer;
static GBitmap *s_spinner[SPINNER_FRAMES];
static int s_spinner_frame;
static int s_state = STATE_PAUSED;
static uint8_t s_volume_command;
static int s_kind;                  // 0 an audiobook, 1 an EPUB read aloud
static int s_volume = -1;           // the phone's volume step, -1 until the phone has told us
static int s_speed;                 // the phone's playback speed in hundredths (120 = 1.2x), 0 when it cannot be changed
static Window *s_menu_window;
static MenuLayer *s_menu_layer;
static int s_boost;                 // the phone's volume boost in dB (0 = off)
static Window *s_boost_window;
static ActionBarLayer *s_boost_bar;
static TextLayer *s_boost_value_layer;
static TextLayer *s_boost_hint_layer;
static char s_boost_text[16];
static Window *s_speed_window;
static ActionBarLayer *s_speed_bar;
static TextLayer *s_speed_value_layer;
static TextLayer *s_speed_hint_layer;
static char s_speed_text[16];
typedef struct {
  int total;                       // rows in the whole list, 0 until the phone has answered
  int loaded;                      // rows received so far
  char labels[MAX_ROWS][LABEL_LEN];
} ListRows;
// The shelves stay in memory between opens of Books: the last answer is shown at once, and a new one replaces it (about 1 KB)
static ListRows s_shelf_rows;

typedef struct {
  Window *window;
  MenuLayer *menu;
  int level;
  int shelf;                       // for LEVEL_BOOKS: the shelf these books are on
  bool waiting;                    // a page was asked for and has not come yet
  ListRows *rows;                  // the shelves use s_shelf_rows; the other lists have their own, freed when they close
} ListWin;
static ListWin *s_lists[3];        // the open list of each level
static bool s_book_pending;        // a book was chosen and the phone has not answered yet
static int s_pick_shelf;
static int s_pick_item;
static bool s_volume_pending;       // a volume press was sent and its answer has not come yet

// Short tick when a button is pressed; a longer one when the volume really moved one step
static void buzz_press(void) {
  static const uint32_t pattern[] = {25};
  vibes_enqueue_custom_pattern((VibePattern){.durations = pattern, .num_segments = 1});
}

static void buzz_volume_step(void) {
  static const uint32_t pattern[] = {60};
  vibes_enqueue_custom_pattern((VibePattern){.durations = pattern, .num_segments = 1});
}

static uint32_t s_position;   // seconds into the book
static uint32_t s_duration;   // seconds in the book
static uint32_t s_chapter_position;  // same units, into the current chapter
static uint32_t s_chapter_duration;  // 0 when the phone does not know where the chapter ends
static char s_chapter[MAX_CHAPTER];
static char s_time[32];
static char s_clock[8];
static int s_status_full_w;
#define CLOCK_WIDTH 36

static char s_title[MAX_TITLE];
static char s_status[48];

// h:mm for a time in the book
static void format_hours(char *out, size_t size, uint32_t seconds) {
  snprintf(out, size, "%lu:%02lu", (unsigned long)(seconds / 3600), (unsigned long)((seconds / 60) % 60));
}

static void draw_bar(Layer *layer, GContext *ctx, uint32_t position, uint32_t duration) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_round_rect(ctx, bounds, 2);
  if (duration > 0) {
    int fill = (int)(((uint64_t)(bounds.size.w - 4) * position) / duration);
    if (fill > bounds.size.w - 4) fill = bounds.size.w - 4;
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, GRect(2, 2, fill, bounds.size.h - 4), 0, GCornerNone);
  }
}

static void progress_update_proc(Layer *layer, GContext *ctx) {
  draw_bar(layer, ctx, s_position, s_duration);
}

static void chapter_progress_update_proc(Layer *layer, GContext *ctx) {
  draw_bar(layer, ctx, s_chapter_position, s_chapter_duration);
}

// The time of day, small, to the right of the status
static void update_clock(void) {
  time_t now = time(NULL);
  strftime(s_clock, sizeof(s_clock), clock_is_24h_style() ? "%H:%M" : "%l:%M", localtime(&now));
  const char *shown = s_clock[0] == ' ' ? s_clock + 1 : s_clock;
  text_layer_set_text(s_clock_layer, shown);
}

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  update_clock();
}

// Shows s_status; a status too long to fit beside the clock takes the whole width and hides the clock
static void show_status(void) {
  GRect frame = layer_get_frame(text_layer_get_layer(s_status_layer));
  int room = s_status_full_w - CLOCK_WIDTH;
  GSize size = graphics_text_layout_get_content_size(s_status, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
                                                     GRect(0, 0, 200, 32), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft);
  bool fits = size.w <= room;
  frame.size.w = fits ? room : s_status_full_w;
  layer_set_frame(text_layer_get_layer(s_status_layer), frame);
  layer_set_hidden(text_layer_get_layer(s_clock_layer), !fits);
  text_layer_set_text(s_status_layer, s_status);
}

static void spinner_step(void *data) {
  s_spinner_timer = NULL;
  s_spinner_frame = (s_spinner_frame + 1) % SPINNER_FRAMES;
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_spinner[s_spinner_frame]);
  s_spinner_timer = app_timer_register(SPINNER_MS, spinner_step, NULL);
}

static void spinner_start(void) {
  if (s_spinner_timer) {
    return;
  }
  s_spinner_frame = 0;
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_spinner[0]);
  s_spinner_timer = app_timer_register(SPINNER_MS, spinner_step, NULL);
}

static void spinner_stop(void) {
  if (s_spinner_timer) {
    app_timer_cancel(s_spinner_timer);
    s_spinner_timer = NULL;
  }
}

static void buzz_failure(void) {
  static const uint32_t pattern[] = {120, 100, 120};
  vibes_enqueue_custom_pattern((VibePattern){.durations = pattern, .num_segments = 3});
}

static void update_ui(int state) {
  if (state == STATE_ERROR && s_state != STATE_ERROR) {
    buzz_failure();
  }
  s_state = state;
  const char *status = "";
  GBitmap *select_icon = s_icon_play;

  switch (state) {
    case STATE_PLAYING:
      status = s_kind == 1 ? "Reading" : "Playing";
      select_icon = s_icon_pause;
      break;
    case STATE_PAUSED:
      status = "Paused";
      break;
    case STATE_LOADING:
      status = "Starting...";
      break;
    case STATE_ERROR:
      status = "Can't play";
      break;
    case STATE_NOTHING_TO_PLAY:
    default:
      status = "Nothing to play";
      snprintf(s_title, sizeof(s_title), "Play a book in Selbershelf on the phone first");
      break;
  }

  snprintf(s_status, sizeof(s_status), "%s", status);
  show_status();
  text_layer_set_text(s_title_layer, s_title);
  text_layer_set_text(s_chapter_layer, s_chapter);
  text_layer_set_text(s_time_layer, s_time);
  layer_mark_dirty(s_progress_layer);
  layer_mark_dirty(s_chapter_progress_layer);
  if (state == STATE_LOADING) {
    spinner_start();
  } else {
    spinner_stop();
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, select_icon);
  }
}

static void lists_close_all(void);
static void list_received(DictionaryIterator *iter);
static ListWin *list_open(int level, int shelf);

static void show_no_answer(void *data) {
  s_answer_timer = NULL;
  lists_close_all();
  buzz_failure();
  spinner_stop();
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_icon_play);
  snprintf(s_status, sizeof(s_status), "No answer");
  snprintf(s_title, sizeof(s_title), "Is the Pebble app connected and Selbershelf installed?");
  show_status();
  text_layer_set_text(s_title_layer, s_title);
}

// --- Commands to the phone ---
static void queue_refused(int slot, AppMessageResult reason);
static void poll_missed(void *data);
// Every message to the phone goes through one queue (send_queue.h, the decisions are tested on the host). A message waits in the
// queue until the phone takes it (the outbox reports it sent). A refusal (the phone app is not running yet, the outbox is busy) is
// retried every SEND_RETRY_MS until SEND_GRACE_MS after the message was made; then "No answer" is shown and the skip presses that
// the phone never took are dropped. Each message carries its sequence id (Seq): the phone does a message once even when a retry
// arrives after it was already taken. Skip presses are counted (key Count) in the newest message of the queue.
static SendQueue s_queue;
typedef struct {
  uint8_t command;                // a command (a skip message takes its command from its count)
  bool has_args;                  // a command with numbers (a list page, a book to start)
  uint8_t level, shelf, item, format;
  uint32_t answer_ms;             // how long the answer is waited for once the phone has taken the message
  AppTimerCallback on_no_answer;  // what runs when that answer does not come
  AppTimer *retry_timer;
} QueuedCmd;
static QueuedCmd s_cmd[SEND_QUEUE_MAX];

static uint32_t now_ms(void) {
  uint16_t ms = 0;
  time_t s = time_ms(NULL, &ms);
  return (uint32_t)s * 1000u + ms;
}

static void queue_pump(void);

static void queue_retry(void *data) {
  int slot = (int)(intptr_t)data;
  s_cmd[slot].retry_timer = NULL;
  sq_retry_due(&s_queue, slot);
  queue_pump();
}

static void show_connecting(void) {
  snprintf(s_status, sizeof(s_status), "Connecting...");
  show_status();
}

// Writes the message of a queue slot into the outbox and sends it
static AppMessageResult queue_send_now(int slot) {
  const SendEntry *e = &s_queue.e[slot];
  DictionaryIterator *iter;
  AppMessageResult result = app_message_outbox_begin(&iter);
  if (result != APP_MSG_OK) {
    return result;
  }
  if (e->is_skip) {
    dict_write_uint8(iter, MESSAGE_KEY_Command, sq_is_back(e) ? CMD_SKIP_BACK : CMD_SKIP_FORWARD);
    dict_write_uint8(iter, MESSAGE_KEY_Count, (uint8_t)sq_presses(e));
  } else {
    const QueuedCmd *c = &s_cmd[slot];
    dict_write_uint8(iter, MESSAGE_KEY_Command, c->command);
    if (c->has_args) {
      dict_write_uint8(iter, MESSAGE_KEY_ListLevel, c->level);
      dict_write_uint8(iter, MESSAGE_KEY_ArgShelf, c->shelf);
      dict_write_uint8(iter, MESSAGE_KEY_ArgItem, c->item);
      dict_write_uint8(iter, MESSAGE_KEY_ArgFormat, c->format);
    }
  }
  dict_write_uint16(iter, MESSAGE_KEY_Seq, e->seq);
  dict_write_end(iter);
  return app_message_outbox_send();
}

// The message is handed to the outbox (from now on it is frozen). Sent: its answer timer runs.
static void queue_try(int slot) {
  sq_attempt(&s_queue, slot);
  AppMessageResult result = queue_send_now(slot);
  if (result != APP_MSG_OK) {
    queue_refused(slot, result);
    return;
  }
  sq_sent(&s_queue, slot);
  if (s_answer_timer) {
    app_timer_cancel(s_answer_timer);
  }
  s_answer_timer = app_timer_register(s_cmd[slot].answer_ms, s_cmd[slot].on_no_answer, NULL);
}

// The oldest message goes out when nothing is in flight and it is not waiting for its retry (see sq_next)
static void queue_pump(void) {
  int slot = sq_next(&s_queue);
  if (slot >= 0) {
    queue_try(slot);
  }
}

// The outbox refused the message, or failed it in flight: it is retried within the grace period, else the error is shown
static void queue_refused(int slot, AppMessageResult reason) {
  QueuedCmd *c = &s_cmd[slot];
  APP_LOG(APP_LOG_LEVEL_INFO, "Message seq %d refused: %d", (int)s_queue.e[slot].seq, (int)reason);
  if (s_answer_timer) {
    app_timer_cancel(s_answer_timer);
    s_answer_timer = NULL;
  }
  int32_t wait = sq_refused(&s_queue, slot, now_ms(), SEND_GRACE_MS, SEND_RETRY_MS);
  if (wait < 0) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "Message %d given up: the phone did not take it; pending presses dropped", (int)s_queue.e[slot].seq);
    show_no_answer(NULL);
    queue_pump();
    return;
  }
  show_connecting();
  c->retry_timer = app_timer_register((uint32_t)wait, queue_retry, (void *)(intptr_t)slot);
}

// Queues a command with its numbers (or none) and sends it when it is its turn. False only when every queue slot is in use.
static bool queue_command(uint8_t command, bool has_args, int level, int shelf, int item, int format, uint32_t answer_ms,
                          AppTimerCallback on_no_answer) {
  int slot = sq_push(&s_queue, now_ms());
  if (slot < 0) {
    return false;
  }
  QueuedCmd *c = &s_cmd[slot];
  c->command = command;
  c->has_args = has_args;
  c->level = (uint8_t)level;
  c->shelf = (uint8_t)shelf;
  c->item = (uint8_t)item;
  c->format = (uint8_t)format;
  c->answer_ms = answer_ms;
  c->on_no_answer = on_no_answer;
  c->retry_timer = NULL;
  queue_pump();
  return true;
}

// One skip press (step -1 is back, Up; +1 is forward, Down). It joins the newest message when that is a skip not yet handed to the
// outbox (see send_queue.h), so the presses made while the phone is busy go out as one message with a count.
static void skip_press(int step) {
  int slot = sq_press_skip(&s_queue, step, now_ms());
  if (slot == -1) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "No free slot for a skip press");
    show_no_answer(NULL);
    return;
  }
  if (slot >= 0) {
    s_cmd[slot].answer_ms = ANSWER_TIMEOUT_MS;
    s_cmd[slot].on_no_answer = show_no_answer;
  }
  queue_pump();
}

// Sends a command and waits for the phone to answer with what is playing (a few seconds, after the grace period of a refusal)
static void send_command_with_timeout(uint8_t command, uint32_t timeout_ms) {
  APP_LOG(APP_LOG_LEVEL_INFO, "Sending command %d", (int)command);
  if (!queue_command(command, false, 0, 0, 0, 0, timeout_ms, show_no_answer)) {
    show_no_answer(NULL);
  }
}

static void send_command(uint8_t command) {
  send_command_with_timeout(command, ANSWER_TIMEOUT_MS);
}

// Liveness while Playing: the phone only sends a status when something changes (a 20 s progress step, a new chapter), so a
// silent phone and a steady book look the same. While Playing the watch therefore asks for the status (CMD_HELLO) every
// PLAYING_POLL_MS and expects the answer. Two misses in a row show "No answer" (the phone drops a HELLO that comes within
// 2 s of its last status, so one miss is not proof). Any reply re-arms the poll; the chain stops once it shows "No answer".
static void poll_rearm(void);
static void playing_poll(void *data);

static void poll_missed(void *data) {
  s_answer_timer = NULL;
  if (s_state != STATE_PLAYING) return;
  if (++s_poll_misses >= 2) {
    show_no_answer(NULL);
    return;
  }
  s_poll_timer = app_timer_register(POLL_RETRY_MS, playing_poll, NULL);
}

static void playing_poll(void *data) {
  s_poll_timer = NULL;
  if (s_state != STATE_PLAYING) return;
  if (s_answer_timer || sq_head(&s_queue) >= 0) {
    // A command is waiting for its answer or is queued: that answer counts as the status too
    s_poll_timer = app_timer_register(PLAYING_POLL_MS, playing_poll, NULL);
    return;
  }
  queue_command(CMD_HELLO, false, 0, 0, 0, 0, ANSWER_TIMEOUT_MS, poll_missed);
}

static void poll_rearm(void) {
  s_poll_misses = 0;
  if (s_poll_timer) app_timer_cancel(s_poll_timer);
  s_poll_timer = NULL;
  if (s_state == STATE_PLAYING) s_poll_timer = app_timer_register(PLAYING_POLL_MS, playing_poll, NULL);
}

static void speed_changed(void);
static void boost_changed(void);
static void menu_open(void);

static void inbox_received(DictionaryIterator *iter, void *context) {
  if (dict_find(iter, MESSAGE_KEY_ListLevel)) {
    list_received(iter);
    return;
  }
  Tuple *state = dict_find(iter, MESSAGE_KEY_State);
  Tuple *title = dict_find(iter, MESSAGE_KEY_Title);
  if (!state) {
    return;
  }
  // The answer to a chosen book: the lists have done their job
  if (s_book_pending) {
    s_book_pending = false;
    lists_close_all();
  }
  if (s_answer_timer) {
    app_timer_cancel(s_answer_timer);
    s_answer_timer = NULL;
  }
  if (title) {
    snprintf(s_title, sizeof(s_title), "%s", title->value->cstring);
  }
  Tuple *chapter = dict_find(iter, MESSAGE_KEY_Chapter);
  Tuple *number = dict_find(iter, MESSAGE_KEY_ChapterNumber);
  Tuple *count = dict_find(iter, MESSAGE_KEY_ChapterCount);
  Tuple *position = dict_find(iter, MESSAGE_KEY_Position);
  Tuple *duration = dict_find(iter, MESSAGE_KEY_Duration);
  if (position) s_position = position->value->uint32;
  if (duration) s_duration = duration->value->uint32;
  Tuple *chapter_position = dict_find(iter, MESSAGE_KEY_ChapterPosition);
  Tuple *chapter_duration = dict_find(iter, MESSAGE_KEY_ChapterDuration);
  if (chapter_position) s_chapter_position = chapter_position->value->uint32;
  if (chapter_duration) s_chapter_duration = chapter_duration->value->uint32;
  // The length counts the terminating zero: indexing cstring[0] reads a zero-length array (bounds warning)
  if (chapter && chapter->length > 1) {
    // The chapter's name; its number only when it has none
    snprintf(s_chapter, sizeof(s_chapter), "%s", chapter->value->cstring);
  } else if (number && count && number->value->uint16 > 0) {
    snprintf(s_chapter, sizeof(s_chapter), "Chapter %d/%d", (int)number->value->uint16, (int)count->value->uint16);
  } else if (chapter) {
    s_chapter[0] = '\0';
  }
  Tuple *kind = dict_find(iter, MESSAGE_KEY_Kind);
  if (kind) s_kind = kind->value->uint8;
  if (s_kind == 1) {
    // An EPUB: the position is the percentage in hundredths of a percent
    snprintf(s_time, sizeof(s_time), "%lu%%", (unsigned long)(s_position / 100));
  } else if (s_duration > 0) {
    char at[12], total[12];
    format_hours(at, sizeof(at), s_position);
    format_hours(total, sizeof(total), s_duration);
    snprintf(s_time, sizeof(s_time), "%s / %s", at, total);
  } else {
    s_time[0] = '\0';
  }
  Tuple *speed = dict_find(iter, MESSAGE_KEY_Speed);
  if (speed) {
    s_speed = speed->value->uint16;
    speed_changed();
  }
  Tuple *boost = dict_find(iter, MESSAGE_KEY_Boost);
  if (boost) {
    s_boost = boost->value->uint8;
    boost_changed();
  }
  Tuple *volume = dict_find(iter, MESSAGE_KEY_Volume);
  if (volume) {
    int step = volume->value->uint8;
    if (s_volume_pending && s_volume >= 0 && step != s_volume) {
      buzz_volume_step();  // not at the top or bottom: the volume really moved
    }
    s_volume = step;
    s_volume_pending = false;
  }
  update_ui(state->value->uint8);
  poll_rearm();
  if (state->value->uint8 == STATE_LOADING) {
    // The phone says it is starting: wait for it to say playing, but not forever
    s_answer_timer = app_timer_register(START_WAIT_MS, show_no_answer, NULL);
  }
}

static void inbox_dropped(AppMessageResult reason, void *context) {
  APP_LOG(APP_LOG_LEVEL_WARNING, "Message dropped: %d", (int)reason);
}

// The phone took a message: it is done (the answer timer goes on until its answer)
static void outbox_sent(DictionaryIterator *iter, void *context) {
  Tuple *seq = dict_find(iter, MESSAGE_KEY_Seq);
  if (!seq) return;
  sq_taken(&s_queue, seq->value->uint16);
  queue_pump();
}

// The phone refused a message in flight (the app is not running, the link dropped): it is retried within the grace period
static void outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *context) {
  Tuple *seq = dict_find(iter, MESSAGE_KEY_Seq);
  int slot = seq ? sq_find_seq(&s_queue, seq->value->uint16) : -1;
  if (slot >= 0 && s_queue.e[slot].in_flight) {
    queue_refused(slot, reason);
  } else {
    APP_LOG(APP_LOG_LEVEL_WARNING, "Message failed to send: %d", (int)reason);
  }
}

static void up_click_handler(ClickRecognizerRef recognizer, void *context) {
  buzz_press();
  skip_press(-1);
}

static void select_click_handler(ClickRecognizerRef recognizer, void *context) {
  buzz_press();
  if (s_state == STATE_PLAYING) {
    send_command(CMD_PLAY_PAUSE);
    return;
  }
  // Starting the book can take a few seconds (the server answers first): show it at once, without an old "No answer" hint
  snprintf(s_status, sizeof(s_status), "Starting...");
  show_status();
  s_title[0] = '\0';
  text_layer_set_text(s_title_layer, s_title);
  spinner_start();
  s_state = STATE_LOADING;
  send_command_with_timeout(CMD_PLAY_PAUSE, START_ANSWER_MS);
}

static void down_click_handler(ClickRecognizerRef recognizer, void *context) {
  buzz_press();
  skip_press(1);
}

// Long press: Up is volume up, Down is volume down, repeating while held
static void volume_step(void *data) {
  s_volume_pending = true;
  send_command(s_volume_command);
  s_volume_timer = app_timer_register(VOLUME_REPEAT_MS, volume_step, NULL);
}

static void volume_stop(void) {
  if (s_volume_timer) {
    app_timer_cancel(s_volume_timer);
    s_volume_timer = NULL;
  }
  // Put the skip arrows back
  if (s_action_bar) {
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_UP, s_icon_back);
    action_bar_layer_set_icon(s_action_bar, BUTTON_ID_DOWN, s_icon_forward);
  }
}

static void volume_start(uint8_t command) {
  volume_stop();
  s_volume_command = command;
  // While held, the arrow of that button shows + or -
  action_bar_layer_set_icon(s_action_bar, command == CMD_VOLUME_UP ? BUTTON_ID_UP : BUTTON_ID_DOWN,
                            command == CMD_VOLUME_UP ? s_icon_plus : s_icon_minus);
  volume_step(NULL);
}

static void up_long_down_handler(ClickRecognizerRef recognizer, void *context) {
  volume_start(CMD_VOLUME_UP);
}

static void down_long_down_handler(ClickRecognizerRef recognizer, void *context) {
  volume_start(CMD_VOLUME_DOWN);
}

static void long_up_handler(ClickRecognizerRef recognizer, void *context) {
  volume_stop();
}

static void select_long_handler(ClickRecognizerRef recognizer, void *context) {
  menu_open();
}

static void click_config_provider(void *context) {
  window_long_click_subscribe(BUTTON_ID_UP, LONG_PRESS_MS, up_long_down_handler, long_up_handler);
  window_long_click_subscribe(BUTTON_ID_DOWN, LONG_PRESS_MS, down_long_down_handler, long_up_handler);
  window_long_click_subscribe(BUTTON_ID_SELECT, LONG_PRESS_MS, select_long_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_UP, up_click_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, select_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, down_click_handler);
}

// Sends a command with numbers (the list to show, the book to start) and waits for the phone's answer. False only when no
// queue slot is free (see queue_command).
static bool send_with_args(uint8_t command, int level, int shelf, int item, int format, uint32_t timeout_ms) {
  return queue_command(command, true, level, shelf, item, format, timeout_ms, show_no_answer);
}

// --- Choosing a book: the shelves, then the books of a shelf, then (if there are two) audio or EPUB ---

// A list request. A refusal is retried within the grace period like any command (see queue_refused)
static void browse_send(int level, int shelf, int first_row) {
  if (!send_with_args(CMD_BROWSE, level, shelf, first_row, FORMAT_ASK, LIST_ANSWER_MS) && !s_answer_timer) {
    s_answer_timer = app_timer_register(LIST_ANSWER_MS, show_no_answer, NULL);
  }
}

static void list_request(ListWin *list, int first_row) {
  list->waiting = true;
  APP_LOG(APP_LOG_LEVEL_INFO, "Asking for level %d shelf %d from row %d", list->level, list->shelf, first_row);
  browse_send(list->level, list->shelf, first_row);
}

static uint16_t list_num_rows(MenuLayer *layer, uint16_t section, void *data) {
  ListWin *list = data;
  return list->rows->total > 0 ? list->rows->total : 1;
}

static void list_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *data) {
  ListWin *list = data;
  const char *text = "Loading...";
  if (list->rows->total == 0) {
    // nothing yet
  } else if (index->row < list->rows->loaded) {
    text = list->rows->labels[index->row];
  }
  menu_cell_basic_draw(ctx, cell, text, NULL, NULL);
}

// Asks for the next page only when the selection gets near the end of what has arrived: a list is never loaded in full
static void list_load_more(ListWin *list, int selected_row) {
  if (list->level == LEVEL_FORMATS || list->waiting || list->rows->loaded >= list->rows->total || list->rows->total == 0) {
    return;
  }
  if (selected_row >= list->rows->loaded - 2) {
    list_request(list, list->rows->loaded);
  }
}

static void list_selection_changed(MenuLayer *layer, MenuIndex new_index, MenuIndex old_index, void *data) {
  list_load_more(data, new_index.row);
}

static void list_select(MenuLayer *layer, MenuIndex *index, void *data) {
  ListWin *list = data;
  if (list->rows->total == 0 || index->row >= list->rows->loaded) {
    return;
  }
  buzz_press();
  if (list->level == LEVEL_SHELVES) {
    list_open(LEVEL_BOOKS, index->row);
  } else if (list->level == LEVEL_BOOKS) {
    s_pick_shelf = list->shelf;
    s_pick_item = index->row;
    s_book_pending = true;
    send_with_args(CMD_START_BOOK, 0, s_pick_shelf, s_pick_item, FORMAT_ASK, START_ANSWER_MS);
  } else {
    s_book_pending = true;
    send_with_args(CMD_START_BOOK, 0, s_pick_shelf, s_pick_item, index->row, START_ANSWER_MS);
  }
}

static void list_window_load(Window *window) {
  ListWin *list = window_get_user_data(window);
  Layer *root = window_get_root_layer(window);
  list->menu = menu_layer_create(layer_get_bounds(root));
  menu_layer_set_callbacks(list->menu, list, (MenuLayerCallbacks){
    .get_num_rows = list_num_rows,
    .draw_row = list_draw_row,
    .select_click = list_select,
    .selection_changed = list_selection_changed,
  });
  menu_layer_set_click_config_onto_window(list->menu, window);
  layer_add_child(root, menu_layer_get_layer(list->menu));
}

static void list_window_unload(Window *window) {
  ListWin *list = window_get_user_data(window);
  menu_layer_destroy(list->menu);
  s_lists[list->level] = NULL;
  if (list->waiting && s_answer_timer) {
    // Left the list while a page was on its way: nobody is waiting for the answer any more
    app_timer_cancel(s_answer_timer);
    s_answer_timer = NULL;
  }
  if (list->level == LEVEL_FORMATS) {
    s_book_pending = false;
  }
  if (list->level != LEVEL_SHELVES) {
    free(list->rows);
  }
  window_destroy(list->window);
  free(list);
}

// Opens a list of that level and asks the phone for its first page; the rest is asked for as the pages arrive
static ListWin *list_open(int level, int shelf) {
  if (s_lists[level]) {
    return s_lists[level];
  }
  ListWin *list = calloc(1, sizeof(ListWin));
  if (!list) {
    return NULL;
  }
  list->rows = level == LEVEL_SHELVES ? &s_shelf_rows : calloc(1, sizeof(ListRows));
  if (!list->rows) {
    free(list);
    return NULL;
  }
  list->level = level;
  list->shelf = shelf;
  list->window = window_create();
  window_set_user_data(list->window, list);
  window_set_window_handlers(list->window, (WindowHandlers){.load = list_window_load, .unload = list_window_unload});
  s_lists[level] = list;
  window_stack_push(list->window, true);
  if (level != LEVEL_FORMATS) {
    list_request(list, 0);   // the rows already there (the shelves of the last open) are shown until the answer comes
  }
  return list;
}

// A page of a list from the phone
static void list_received(DictionaryIterator *iter) {
  if (s_answer_timer) {
    app_timer_cancel(s_answer_timer);
    s_answer_timer = NULL;
  }
  Tuple *level_t = dict_find(iter, MESSAGE_KEY_ListLevel);
  Tuple *total_t = dict_find(iter, MESSAGE_KEY_ListTotal);
  Tuple *start_t = dict_find(iter, MESSAGE_KEY_ListStart);
  Tuple *text_t = dict_find(iter, MESSAGE_KEY_List);
  if (!level_t || !total_t || !start_t) {
    return;
  }
  int level = level_t->value->uint8;
  if (level < 0 || level > LEVEL_FORMATS) {
    return;
  }
  ListWin *list = s_lists[level];
  if (!list && level == LEVEL_FORMATS && s_book_pending) {
    list = list_open(level, s_pick_shelf);   // the answer to a chosen book that has two formats
  }
  // A page of the shelves is kept even when Books was left: the next open shows it at once. Other pages of a list that was left
  // are dropped (a late page must not bring the list back).
  ListRows *rows = list ? list->rows : (level == LEVEL_SHELVES ? &s_shelf_rows : NULL);
  if (!rows) {
    return;
  }
  if (level == LEVEL_FORMATS) {
    s_book_pending = false;
  }
  if (list) {
    list->waiting = false;
  }
  int total = total_t->value->uint8;
  int row = start_t->value->uint8;
  rows->total = total > MAX_ROWS ? MAX_ROWS : total;
  if (row == 0) {
    rows->loaded = 0;   // a first page replaces what was there
  }
  if (text_t) {
    const char *p = text_t->value->cstring;
    while (*p && row < rows->total) {
      int n = 0;
      while (p[n] && p[n] != '\n') {
        n++;
      }
      int copy = n < LABEL_LEN - 1 ? n : LABEL_LEN - 1;
      memcpy(rows->labels[row], p, copy);
      rows->labels[row][copy] = '\0';
      row++;
      p += n;
      if (*p == '\n') {
        p++;
      }
    }
  }
  if (row > rows->loaded) {
    rows->loaded = row;
  }
  if (list) {
    menu_layer_reload_data(list->menu);
    list_load_more(list, menu_layer_get_selected_index(list->menu).row);
  }
}

static void lists_close_all(void) {
  s_book_pending = false;
  for (int level = LEVEL_FORMATS; level >= LEVEL_SHELVES; level--) {
    if (s_lists[level]) {
      window_stack_remove(s_lists[level]->window, false);
    }
  }
  if (s_menu_window) {
    window_stack_remove(s_menu_window, false);
  }
}

// "1.2x"; the phone sends hundredths
static const char *speed_string(void) {
  if (s_speed == 0) {
    return "Not available";
  }
  snprintf(s_speed_text, sizeof(s_speed_text), "%d.%dx", s_speed / 100, (s_speed / 10) % 10);
  return s_speed_text;
}

// The speed screen: Up and Down change the speed by 0.1 (repeating while held), Select or Back leave
static void speed_up_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_speed > 0) {
    buzz_press();
    send_command(CMD_SPEED_UP);
  }
}

static void speed_down_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_speed > 0) {
    buzz_press();
    send_command(CMD_SPEED_DOWN);
  }
}

static void speed_leave_handler(ClickRecognizerRef recognizer, void *context) {
  window_stack_pop(true);
}

static void speed_click_config_provider(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, SPEED_REPEAT_MS, speed_up_handler);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, SPEED_REPEAT_MS, speed_down_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, speed_leave_handler);
}

static void speed_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  // The + and - stay on the Up and Down buttons all the time, like the volume arrows on the main screen
  s_speed_bar = action_bar_layer_create();
  action_bar_layer_add_to_window(s_speed_bar, window);
  action_bar_layer_set_click_config_provider(s_speed_bar, speed_click_config_provider);
  action_bar_layer_set_icon(s_speed_bar, BUTTON_ID_UP, s_icon_plus);
  action_bar_layer_set_icon(s_speed_bar, BUTTON_ID_DOWN, s_icon_minus);
  bounds.size.w -= ACTION_BAR_WIDTH;
  s_speed_value_layer = text_layer_create(GRect(0, bounds.size.h / 2 - 34, bounds.size.w, 50));
  text_layer_set_font(s_speed_value_layer, fonts_get_system_font(FONT_KEY_BITHAM_42_BOLD));
  text_layer_set_text_alignment(s_speed_value_layer, GTextAlignmentCenter);
  text_layer_set_background_color(s_speed_value_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_speed_value_layer));
  s_speed_hint_layer = text_layer_create(GRect(0, 4, bounds.size.w, 22));
  text_layer_set_font(s_speed_hint_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
  text_layer_set_text_alignment(s_speed_hint_layer, GTextAlignmentCenter);
  text_layer_set_text(s_speed_hint_layer, "Playback speed");
  text_layer_set_background_color(s_speed_hint_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_speed_hint_layer));
  text_layer_set_text(s_speed_value_layer, speed_string());
}

static void speed_window_unload(Window *window) {
  text_layer_destroy(s_speed_value_layer);
  text_layer_destroy(s_speed_hint_layer);
  action_bar_layer_destroy(s_speed_bar);
  s_speed_bar = NULL;
  s_speed_value_layer = NULL;
  s_speed_hint_layer = NULL;
  window_destroy(s_speed_window);
  s_speed_window = NULL;
}

static void speed_open(void) {
  s_speed_window = window_create();
  window_set_background_color(s_speed_window, GColorWhite);
  window_set_window_handlers(s_speed_window, (WindowHandlers){.load = speed_window_load, .unload = speed_window_unload});
  window_stack_push(s_speed_window, true);
}

// A new speed from the phone: refresh whichever of the menu and the speed screen is open
static void speed_changed(void) {
  if (s_speed_value_layer) {
    text_layer_set_text(s_speed_value_layer, speed_string());
  }
  if (s_menu_layer) {
    menu_layer_reload_data(s_menu_layer);
  }
}

// "Off", or "+15 dB"; the phone sends decibels
static const char *boost_string(void) {
  if (s_boost <= 0) {
    return "Off";
  }
  snprintf(s_boost_text, sizeof(s_boost_text), "+%d dB", s_boost);
  return s_boost_text;
}

// The volume boost screen (past the phone's maximum volume, for the book and read aloud alike): Up and Down change it by 5 dB
static void boost_up_handler(ClickRecognizerRef recognizer, void *context) {
  buzz_press();
  send_command(CMD_BOOST_UP);
}

static void boost_down_handler(ClickRecognizerRef recognizer, void *context) {
  buzz_press();
  send_command(CMD_BOOST_DOWN);
}

static void boost_leave_handler(ClickRecognizerRef recognizer, void *context) {
  window_stack_pop(true);
}

static void boost_click_config_provider(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, SPEED_REPEAT_MS, boost_up_handler);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, SPEED_REPEAT_MS, boost_down_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, boost_leave_handler);
}

static void boost_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  s_boost_bar = action_bar_layer_create();
  action_bar_layer_add_to_window(s_boost_bar, window);
  action_bar_layer_set_click_config_provider(s_boost_bar, boost_click_config_provider);
  action_bar_layer_set_icon(s_boost_bar, BUTTON_ID_UP, s_icon_plus);
  action_bar_layer_set_icon(s_boost_bar, BUTTON_ID_DOWN, s_icon_minus);
  bounds.size.w -= ACTION_BAR_WIDTH;
  s_boost_value_layer = text_layer_create(GRect(0, bounds.size.h / 2 - 34, bounds.size.w, 50));
  text_layer_set_font(s_boost_value_layer, fonts_get_system_font(FONT_KEY_BITHAM_34_MEDIUM_NUMBERS));
  text_layer_set_text_alignment(s_boost_value_layer, GTextAlignmentCenter);
  text_layer_set_background_color(s_boost_value_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_boost_value_layer));
  s_boost_hint_layer = text_layer_create(GRect(0, 4, bounds.size.w, 22));
  text_layer_set_font(s_boost_hint_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
  text_layer_set_text_alignment(s_boost_hint_layer, GTextAlignmentCenter);
  text_layer_set_text(s_boost_hint_layer, "Volume boost");
  text_layer_set_background_color(s_boost_hint_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_boost_hint_layer));
  text_layer_set_text(s_boost_value_layer, boost_string());
}

static void boost_window_unload(Window *window) {
  text_layer_destroy(s_boost_value_layer);
  text_layer_destroy(s_boost_hint_layer);
  action_bar_layer_destroy(s_boost_bar);
  s_boost_bar = NULL;
  s_boost_value_layer = NULL;
  s_boost_hint_layer = NULL;
  window_destroy(s_boost_window);
  s_boost_window = NULL;
}

static void boost_open(void) {
  s_boost_window = window_create();
  window_set_background_color(s_boost_window, GColorWhite);
  window_set_window_handlers(s_boost_window, (WindowHandlers){.load = boost_window_load, .unload = boost_window_unload});
  window_stack_push(s_boost_window, true);
}

// A new boost from the phone: refresh whichever of the menu and the boost screen is open
static void boost_changed(void) {
  if (s_boost_value_layer) {
    text_layer_set_text(s_boost_value_layer, boost_string());
  }
  if (s_menu_layer) {
    menu_layer_reload_data(s_menu_layer);
  }
}

// The chapter menu (opened from the main menu's Chapter row): Next chapter, Previous chapter. Select acts at once and the menu stays
// open, so several chapters can be skipped; Back returns to the main menu.
static Window *s_chapter_window;
static MenuLayer *s_chapter_menu_layer;

static uint16_t chapter_num_rows(MenuLayer *layer, uint16_t section, void *data) {
  return 2;
}

static void chapter_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *data) {
  menu_cell_basic_draw(ctx, cell, index->row == 0 ? "Next chapter" : "Previous chapter", NULL, NULL);
}

static void chapter_select(MenuLayer *layer, MenuIndex *index, void *data) {
  // The phone answers with the new status (the chapter on the main screen follows); a short buzz says the press was sent
  buzz_press();
  send_command(index->row == 0 ? CMD_CHAPTER_NEXT : CMD_CHAPTER_PREV);
}

static void chapter_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_chapter_menu_layer = menu_layer_create(layer_get_bounds(root));
  menu_layer_set_callbacks(s_chapter_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = chapter_num_rows,
    .draw_row = chapter_draw_row,
    .select_click = chapter_select,
  });
  menu_layer_set_click_config_onto_window(s_chapter_menu_layer, window);
  layer_add_child(root, menu_layer_get_layer(s_chapter_menu_layer));
}

static void chapter_window_unload(Window *window) {
  menu_layer_destroy(s_chapter_menu_layer);
  s_chapter_menu_layer = NULL;
  window_destroy(s_chapter_window);
  s_chapter_window = NULL;
}

static void chapter_open(void) {
  s_chapter_window = window_create();
  window_set_window_handlers(s_chapter_window, (WindowHandlers){.load = chapter_window_load, .unload = chapter_window_unload});
  window_stack_push(s_chapter_window, true);
}

// The menu: Books, Playback speed, Volume boost, Chapter (opens the chapter menu), then the version (last row, selecting it does nothing).
// Up and Down move, Select opens, Back leaves.
#define MENU_ROW_BOOKS 0
#define MENU_ROW_SPEED 1
#define MENU_ROW_BOOST 2
#define MENU_ROW_CHAPTER 3
#define MENU_ROWS 5

static uint16_t menu_num_rows(MenuLayer *layer, uint16_t section, void *data) {
  return MENU_ROWS;
}

static void menu_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *data) {
  if (index->row == MENU_ROW_BOOKS) {
    menu_cell_basic_draw(ctx, cell, "Books", NULL, NULL);
  } else if (index->row == MENU_ROW_SPEED) {
    menu_cell_basic_draw(ctx, cell, "Playback speed", speed_string(), NULL);
  } else if (index->row == MENU_ROW_BOOST) {
    menu_cell_basic_draw(ctx, cell, "Volume boost", boost_string(), NULL);
  } else if (index->row == MENU_ROW_CHAPTER) {
    menu_cell_basic_draw(ctx, cell, "Chapter", NULL, NULL);
  } else {
    menu_cell_basic_draw(ctx, cell, SELBERSHELF_VERSION_LABEL, NULL, NULL);
  }
}

static void menu_select(MenuLayer *layer, MenuIndex *index, void *data) {
  if (index->row == MENU_ROW_BOOKS) {
    list_open(LEVEL_SHELVES, 0);
  } else if (index->row == MENU_ROW_SPEED) {
    speed_open();
  } else if (index->row == MENU_ROW_BOOST) {
    boost_open();
  } else if (index->row == MENU_ROW_CHAPTER) {
    chapter_open();
  }
}

static void menu_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_menu_layer = menu_layer_create(layer_get_bounds(root));
  menu_layer_set_callbacks(s_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = menu_num_rows,
    .draw_row = menu_draw_row,
    .select_click = menu_select,
  });
  menu_layer_set_click_config_onto_window(s_menu_layer, window);
  layer_add_child(root, menu_layer_get_layer(s_menu_layer));
}

static void menu_window_unload(Window *window) {
  menu_layer_destroy(s_menu_layer);
  s_menu_layer = NULL;
  window_destroy(s_menu_window);
  s_menu_window = NULL;
}

static void menu_open(void) {
  if (s_menu_window) {
    return;
  }
  buzz_press();
  s_menu_window = window_create();
  window_set_window_handlers(s_menu_window, (WindowHandlers){.load = menu_window_load, .unload = menu_window_unload});
  window_stack_push(s_menu_window, true);
}

static void window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  const int content_width = bounds.size.w - ACTION_BAR_WIDTH;
  const int margin = 6;

  s_icon_play = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_PLAY);
  s_icon_pause = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_PAUSE);
  s_icon_back = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_BACK);
  s_icon_forward = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_FORWARD);
  s_icon_plus = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_PLUS);
  s_spinner[0] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_0);
  s_spinner[1] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_1);
  s_spinner[2] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_2);
  s_spinner[3] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_3);
  s_spinner[4] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_4);
  s_spinner[5] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_5);
  s_spinner[6] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_6);
  s_spinner[7] = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_SPIN_7);
  s_icon_minus = gbitmap_create_with_resource(RESOURCE_ID_IMAGE_ICON_MINUS);

  s_action_bar = action_bar_layer_create();
  action_bar_layer_add_to_window(s_action_bar, window);
  action_bar_layer_set_click_config_provider(s_action_bar, click_config_provider);
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_UP, s_icon_back);
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_SELECT, s_icon_play);
  action_bar_layer_set_icon(s_action_bar, BUTTON_ID_DOWN, s_icon_forward);

  const int w = content_width - margin * 2;
  // Top to bottom: the whole book (time and bar), then the chapter (name and bar) at the bottom
  const int chapter_bar_y = bounds.size.h - 14;
  const int chapter_y = chapter_bar_y - 26;
  const int bar_y = chapter_y - 14;
  const int time_y = bar_y - 28;

  const int clock_w = CLOCK_WIDTH;
  s_status_full_w = w;
  s_clock_layer = text_layer_create(GRect(margin + w - clock_w, 8, clock_w, 18));
  text_layer_set_font(s_clock_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_text_alignment(s_clock_layer, GTextAlignmentRight);
  text_layer_set_background_color(s_clock_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_clock_layer));
  update_clock();

  s_status_layer = text_layer_create(GRect(margin, 0, w - clock_w, 32));
  text_layer_set_overflow_mode(s_status_layer, GTextOverflowModeTrailingEllipsis);
  text_layer_set_font(s_status_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD));
  text_layer_set_background_color(s_status_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_status_layer));

  s_title_layer = text_layer_create(GRect(margin, 32, w, time_y - 32));
  text_layer_set_font(s_title_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD));
  text_layer_set_overflow_mode(s_title_layer, GTextOverflowModeTrailingEllipsis);
  text_layer_set_background_color(s_title_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_title_layer));

  s_chapter_layer = text_layer_create(GRect(margin, chapter_y, w, 24));
  text_layer_set_font(s_chapter_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18));
  text_layer_set_overflow_mode(s_chapter_layer, GTextOverflowModeTrailingEllipsis);
  text_layer_set_background_color(s_chapter_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_chapter_layer));

  s_time_layer = text_layer_create(GRect(margin, time_y, w, 28));
  text_layer_set_font(s_time_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  text_layer_set_background_color(s_time_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_time_layer));

  s_chapter_progress_layer = layer_create(GRect(margin, chapter_bar_y, w, 8));
  layer_set_update_proc(s_chapter_progress_layer, chapter_progress_update_proc);
  layer_add_child(root, s_chapter_progress_layer);

  s_progress_layer = layer_create(GRect(margin, bar_y, w, 10));
  layer_set_update_proc(s_progress_layer, progress_update_proc);
  layer_add_child(root, s_progress_layer);

  snprintf(s_status, sizeof(s_status), "Connecting...");
  s_title[0] = '\0';
  s_chapter[0] = '\0';
  s_time[0] = '\0';
  show_status();
  text_layer_set_text(s_title_layer, s_title);
  text_layer_set_text(s_chapter_layer, s_chapter);
  text_layer_set_text(s_time_layer, s_time);
}

static void window_unload(Window *window) {
  text_layer_destroy(s_status_layer);
  text_layer_destroy(s_clock_layer);
  text_layer_destroy(s_title_layer);
  text_layer_destroy(s_chapter_layer);
  text_layer_destroy(s_time_layer);
  layer_destroy(s_progress_layer);
  layer_destroy(s_chapter_progress_layer);
  action_bar_layer_destroy(s_action_bar);
  gbitmap_destroy(s_icon_play);
  gbitmap_destroy(s_icon_pause);
  gbitmap_destroy(s_icon_back);
  gbitmap_destroy(s_icon_forward);
  spinner_stop();
  for (int i = 0; i < SPINNER_FRAMES; i++) {
    gbitmap_destroy(s_spinner[i]);
  }
  gbitmap_destroy(s_icon_plus);
  gbitmap_destroy(s_icon_minus);
  s_action_bar = NULL;
}

static void init(void) {
  s_window = window_create();
  window_set_background_color(s_window, PBL_IF_COLOR_ELSE(GColorWhite, GColorWhite));
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = window_load,
    .unload = window_unload,
  });
  window_stack_push(s_window, true);
  tick_timer_service_subscribe(MINUTE_UNIT, tick_handler);

  app_message_register_inbox_received(inbox_received);
  app_message_register_inbox_dropped(inbox_dropped);
  app_message_register_outbox_sent(outbox_sent);
  app_message_register_outbox_failed(outbox_failed);
  app_message_open(512, 64);   // the outbox must hold a command with its numbers (a start has five: 40 bytes)

  // Ask the phone what is playing
  send_command(CMD_HELLO);
}

static void deinit(void) {
  tick_timer_service_unsubscribe();
  volume_stop();
  if (s_answer_timer) {
    app_timer_cancel(s_answer_timer);
  }
  for (int slot = 0; slot < SEND_QUEUE_MAX; slot++) {
    if (s_cmd[slot].retry_timer) {
      app_timer_cancel(s_cmd[slot].retry_timer);
      s_cmd[slot].retry_timer = NULL;
    }
  }
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
