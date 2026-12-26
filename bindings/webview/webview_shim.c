// The native page engine behind `std.internal.webview.oskl`: WebKitGTK 4.1 on
// Linux, and a named refusal on the platforms whose engine is not written yet.
//
// Why a C bridge and not three Oskel modules: the marshalling is Gtk C calls, an
// Objective-C message send or a COM vtable walk, none of which the Oskel FFI
// vocabulary can express. The toolkit is resolved at run time so that building
// the engine never needs its development package and a machine without it keeps
// the widget's frame and placeholder.
//
// The Linux view is an undecorated, keep-above `GtkWindow` positioned over the
// SDL3 window in screen coordinates. The visible rectangle is the window: the
// page is laid out in a `GtkScrolledWindow` whose child keeps the widget's own
// box and whose adjustments carry the crop offset, which is what makes a
// scrolled view crop instead of reflow -- the same contract the browser host
// implements with a clipping `<div>` around an `<iframe>`.
#include "webview_shim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_reason[512];
static char g_error[512];
static int g_views = 0;
static int g_loads = 0;

// Where this frame's window is and how big it is, which every backend reads and
// none of them owns: X11 needs the origin, Cocoa the height and the pixel ratio,
// Win32 the origin. A backend that does not care ignores it.
static int g_window_origin_x = 0;
static int g_window_origin_y = 0;
static int g_window_width = 1;
static int g_window_height = 1;
static double g_window_scale = 1.0;

void oskel_webview_window(int origin_x, int origin_y, int width, int height, double scale) {
  g_window_origin_x = origin_x;
  g_window_origin_y = origin_y;
  g_window_width = width > 0 ? width : 1;
  g_window_height = height > 0 ? height : 1;
  g_window_scale = scale > 0.0 ? scale : 1.0;
}

static void set_text(char* target, size_t size, const char* text) {
  if (size == 0) return;
  snprintf(target, size, "%s", text ? text : "");
}

int oskel_webview_views(void) { return g_views; }

int oskel_webview_loads(void) { return g_loads; }

const char* oskel_webview_last_error(void) { return g_error; }

#if !defined(_WIN32) && !defined(__APPLE__)

// --------------------------------------------------------------------------- Linux
//
// GTK3 and WebKitGTK 4.1 are reached through `dlopen`, so this file compiles and
// links with no toolkit development package. The declarations below are the
// subset of the two libraries' ABI the engine uses; every type is opaque
// because the bridge only passes pointers back to the library that made them.

#include <dlfcn.h>
#include <limits.h>
#include <math.h>
#include <unistd.h>

// `<limits.h>` only publishes `PATH_MAX` with the POSIX extensions, so a strict
// `-std=c11` build does not see it. The engine only needs a bound for the
// absolute path a relative `file` source turns into.
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct GtkWidget GtkWidget;
typedef struct GtkWindow GtkWindow;
typedef struct GtkScrolledWindow GtkScrolledWindow;
typedef struct GtkAdjustment GtkAdjustment;
typedef struct GdkWindow GdkWindow;
typedef struct GdkScreen GdkScreen;
typedef struct GdkVisual GdkVisual;
typedef struct WebKitWebView WebKitWebView;
typedef struct WebKitSettings WebKitSettings;
typedef struct WebKitWebContext WebKitWebContext;
typedef struct WebKitWebsiteDataManager WebKitWebsiteDataManager;
typedef struct WebKitScriptDialog WebKitScriptDialog;
typedef struct CairoRegion CairoRegion;

/** `GdkRGBA` (GTK3): four doubles. */
typedef struct {
  double red;
  double green;
  double blue;
  double alpha;
} GdkRGBACompat;

/** `cairo_rectangle_int_t`: four 32-bit integers. */
typedef struct {
  int x;
  int y;
  int width;
  int height;
} CairoRectCompat;

/**
 * `GdkGeometry` (GTK3, `gdk/gdkwindow.h`): eight `gint`, two `gdouble` and the
 * `GdkGravity` enum. Only `max_width`/`max_height` are used, through
 * `GDK_HINT_MAX_SIZE`; the window refuses to grow to the child's requisition
 * otherwise, which is what a view smaller than its page needs.
 */
typedef struct {
  int min_width;
  int min_height;
  int max_width;
  int max_height;
  int base_width;
  int base_height;
  int width_inc;
  int height_inc;
  double min_aspect;
  double max_aspect;
  int win_gravity;
} GdkGeometryCompat;

// The enum values the engine passes, copied from GTK3's public headers.
#define GTK_WINDOW_TOPLEVEL 0
#define GTK_POLICY_NEVER 0
#define GDK_HINT_MAX_SIZE (1 << 2)

struct Toolkit {
  void* gtk;
  void* webkit;
  void* cairo;
  int (*gtk_init_check)(int*, char***);
  int (*gtk_events_pending)(void);
  int (*gtk_main_iteration_do)(int);
  GtkWidget* (*gtk_window_new)(int);
  void (*gtk_window_set_decorated)(GtkWindow*, int);
  void (*gtk_window_set_keep_above)(GtkWindow*, int);
  void (*gtk_window_set_skip_taskbar_hint)(GtkWindow*, int);
  void (*gtk_window_set_skip_pager_hint)(GtkWindow*, int);
  void (*gtk_window_set_geometry_hints)(GtkWindow*, GtkWidget*, GdkGeometryCompat*, unsigned);
  void (*gtk_window_move)(GtkWindow*, int, int);
  void (*gtk_window_resize)(GtkWindow*, int, int);
  void (*gtk_container_add)(void*, GtkWidget*);
  GtkWidget* (*gtk_scrolled_window_new)(GtkAdjustment*, GtkAdjustment*);
  void (*gtk_scrolled_window_set_policy)(GtkScrolledWindow*, int, int);
  void (*gtk_scrolled_window_set_propagate_natural_width)(GtkScrolledWindow*, int);
  void (*gtk_scrolled_window_set_propagate_natural_height)(GtkScrolledWindow*, int);
  GtkAdjustment* (*gtk_scrolled_window_get_hadjustment)(GtkScrolledWindow*);
  GtkAdjustment* (*gtk_scrolled_window_get_vadjustment)(GtkScrolledWindow*);
  void (*gtk_adjustment_set_value)(GtkAdjustment*, double);
  void (*gtk_widget_set_size_request)(GtkWidget*, int, int);
  void (*gtk_widget_show_all)(GtkWidget*);
  void (*gtk_widget_hide)(GtkWidget*);
  void (*gtk_widget_destroy)(GtkWidget*);
  GdkWindow* (*gtk_widget_get_window)(GtkWidget*);
  void (*gtk_widget_shape_combine_region)(GtkWidget*, CairoRegion*);
  void (*gtk_widget_set_visual)(GtkWidget*, GdkVisual*);
  void (*gdk_window_resize)(GdkWindow*, int, int);
  void (*gdk_window_raise)(GdkWindow*);
  GdkScreen* (*gdk_screen_get_default)(void);
  GdkVisual* (*gdk_screen_get_rgba_visual)(GdkScreen*);
  GtkWidget* (*webkit_web_view_new)(void);
  void (*webkit_web_view_load_uri)(WebKitWebView*, const char*);
  void (*webkit_web_view_load_html)(WebKitWebView*, const char*, const char*);
  WebKitSettings* (*webkit_web_view_get_settings)(WebKitWebView*);
  void (*webkit_settings_set_enable_javascript)(WebKitSettings*, int);
  void (*webkit_web_view_set_zoom_level)(WebKitWebView*, double);
  void (*webkit_web_view_set_background_color)(WebKitWebView*, const GdkRGBACompat*);
  int (*webkit_web_view_is_loading)(WebKitWebView*);
  // The sandbox half. Every one of these is optional: a WebKitGTK that lacks
  // one keeps the widget usable and reports the guarantee as a gap instead of
  // failing to load the toolkit.
  GtkWidget* (*webkit_web_view_new_with_context)(WebKitWebContext*);
  WebKitWebContext* (*webkit_web_context_new_with_website_data_manager)(WebKitWebsiteDataManager*);
  WebKitWebsiteDataManager* (*webkit_website_data_manager_new_ephemeral)(void);
  void (*webkit_settings_set_allow_file_access_from_file_urls)(WebKitSettings*, int);
  void (*webkit_settings_set_allow_universal_access_from_file_urls)(WebKitSettings*, int);
  void (*webkit_settings_set_enable_developer_extras)(WebKitSettings*, int);
  void (*webkit_script_dialog_close)(WebKitScriptDialog*);
  unsigned long (*g_signal_connect_data)(void*, const char*, void (*)(void), void*, void*, int);
  CairoRegion* (*cairo_region_create)(void);
  int (*cairo_region_union_rectangle)(CairoRegion*, const CairoRectCompat*);
  void (*cairo_region_destroy)(CairoRegion*);
};

static struct Toolkit tk;
static int g_toolkit_state = 0;  // 0 unknown, 1 ready, -1 unavailable
static unsigned long g_parent = 0;
static int g_open = 0;

// The guarantees this backend cannot enforce, comma-separated (empty when it
// enforces all of them), and the one ephemeral context every sandboxed view
// shares. Both are process-lifetime: the context is the equivalent of the
// default one, and a view that outlives a page would otherwise rebuild a
// network process per view.
static char g_sandbox_gaps[96] = "";

struct OskelWebview {
  GtkWidget* window;
  GtkWidget* scrolled;
  GtkWidget* view;
  int source_mode;  // -1 until a page is loaded
  char* source;
  int sandbox;
  int dialog_refused;  // the script-dialog handler is a connection, made once
  int scripts;
  int transparent;
  double zoom;
  double scale;  // the pixel ratio the page zoom was applied at
  int x, y, w, h;
  int content_x, content_y, content_w, content_h;
  int radius;
  int shown;
  struct OskelWebview* next;
};

static struct OskelWebview* g_list = NULL;

/** Appends one guarantee name to the backend's gap list. */
static void add_sandbox_gap(const char* name) {
  size_t used = strlen(g_sandbox_gaps);
  if (used >= sizeof(g_sandbox_gaps) - 1) return;
  snprintf(g_sandbox_gaps + used, sizeof(g_sandbox_gaps) - used, "%s%s", used > 0 ? "," : "", name);
}

// The one ephemeral context every sandboxed view shares, created on the first
// sandboxed view and kept for the life of the process (it is the equivalent of
// WebKit's default context, which is process-lifetime too). A WebKitGTK without
// the three symbols answers NULL and the view falls back to the default context,
// with `storage` reported as a gap.
static WebKitWebContext* g_sandbox_context = NULL;
static int g_sandbox_context_state = 0;  // 0 unknown, 1 ready, -1 unavailable

static WebKitWebContext* sandbox_context(void) {
  if (g_sandbox_context_state != 0) return g_sandbox_context;
  g_sandbox_context_state = -1;
  if (tk.webkit_website_data_manager_new_ephemeral == NULL ||
      tk.webkit_web_context_new_with_website_data_manager == NULL ||
      tk.webkit_web_view_new_with_context == NULL) {
    return NULL;
  }
  WebKitWebsiteDataManager* manager = tk.webkit_website_data_manager_new_ephemeral();
  if (manager == NULL) return NULL;
  g_sandbox_context = tk.webkit_web_context_new_with_website_data_manager(manager);
  if (g_sandbox_context == NULL) return NULL;
  g_sandbox_context_state = 1;
  return g_sandbox_context;
}

// A sandboxed page cannot open a dialog: the handler answers "handled", and
// closing the dialog is what unblocks the page's script, which WebKit holds
// until the dialog goes away.
static int on_script_dialog(void* web_view, void* dialog, void* user_data) {
  (void)web_view;
  (void)user_data;
  if (dialog != NULL && tk.webkit_script_dialog_close != NULL) {
    tk.webkit_script_dialog_close((WebKitScriptDialog*)dialog);
  }
  return 1;
}

static void apply_sandbox_settings(struct OskelWebview* view) {
  WebKitSettings* settings = tk.webkit_web_view_get_settings((WebKitWebView*)view->view);
  if (settings == NULL) return;
  tk.webkit_settings_set_enable_javascript(settings, view->scripts ? 1 : 0);
  if (!view->sandbox) return;
  if (tk.webkit_settings_set_allow_file_access_from_file_urls != NULL) {
    tk.webkit_settings_set_allow_file_access_from_file_urls(settings, 0);
  }
  if (tk.webkit_settings_set_allow_universal_access_from_file_urls != NULL) {
    tk.webkit_settings_set_allow_universal_access_from_file_urls(settings, 0);
  }
  if (tk.webkit_settings_set_enable_developer_extras != NULL) {
    tk.webkit_settings_set_enable_developer_extras(settings, 0);
  }
}

// Refuses a script dialog once per view. A signal handler is a connection, not a
// setting: connecting it on every `load` would stack one handler per call and
// keep a page's dialogs from ever being closed once the first one returned.
static void refuse_script_dialogs(struct OskelWebview* view) {
  if (view->dialog_refused) return;
  if (tk.g_signal_connect_data == NULL || tk.webkit_script_dialog_close == NULL) return;
  // `GCallback` is `void (*)(void)` and a function-pointer cast between
  // incompatible types is what `-Wcast-function-type` refuses, so the handler
  // travels through a union rather than a cast.
  union {
    int (*handler)(void*, void*, void*);
    void (*callback)(void);
  } slot;
  slot.handler = on_script_dialog;
  tk.g_signal_connect_data(view->view, "script-dialog", slot.callback, NULL, NULL, 0);
  view->dialog_refused = 1;
}

static int toolkit_init(void) {
  if (g_toolkit_state != 0) return g_toolkit_state == 1;
  g_toolkit_state = -1;
  const char* display = getenv("DISPLAY");
  if (display == NULL || display[0] == '\0') {
    set_text(g_reason, sizeof(g_reason), "the page engine needs an X11 display (DISPLAY is unset)");
    return 0;
  }
  tk.gtk = dlopen("libgtk-3.so.0", RTLD_NOW | RTLD_GLOBAL);
  if (tk.gtk == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs GTK3 (libgtk-3.so.0 is not installed)");
    return 0;
  }
  tk.webkit = dlopen("libwebkit2gtk-4.1.so.0", RTLD_NOW | RTLD_GLOBAL);
  if (tk.webkit == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs WebKitGTK 4.1 (libwebkit2gtk-4.1.so.0 is not installed)");
    return 0;
  }
  tk.cairo = dlopen("libcairo.so.2", RTLD_NOW | RTLD_GLOBAL);
  if (tk.cairo == NULL) {
    set_text(g_reason, sizeof(g_reason), "the page engine needs cairo (libcairo.so.2)");
    return 0;
  }
#define RESOLVE(field, handle)                                                                    \
  do {                                                                                            \
    *(void**)(&tk.field) = dlsym((handle), #field);                                               \
    if (tk.field == NULL) {                                                                       \
      snprintf(g_reason, sizeof(g_reason), "the page engine is missing the symbol '%s'", #field); \
      return 0;                                                                                   \
    }                                                                                             \
  } while (0)
  // A sandbox symbol the toolkit does not have costs one guarantee, not the
  // engine: the widget keeps working and `sandbox_gaps` names what is missing.
#define RESOLVE_OPTIONAL(field, handle, name) *(void**)(&tk.field) = dlsym((handle), name)
  RESOLVE(gtk_init_check, tk.gtk);
  RESOLVE(gtk_events_pending, tk.gtk);
  RESOLVE(gtk_main_iteration_do, tk.gtk);
  RESOLVE(gtk_window_new, tk.gtk);
  RESOLVE(gtk_window_set_decorated, tk.gtk);
  RESOLVE(gtk_window_set_keep_above, tk.gtk);
  RESOLVE(gtk_window_set_skip_taskbar_hint, tk.gtk);
  RESOLVE(gtk_window_set_skip_pager_hint, tk.gtk);
  RESOLVE(gtk_window_set_geometry_hints, tk.gtk);
  RESOLVE(gtk_window_move, tk.gtk);
  RESOLVE(gtk_window_resize, tk.gtk);
  RESOLVE(gtk_container_add, tk.gtk);
  RESOLVE(gtk_scrolled_window_new, tk.gtk);
  RESOLVE(gtk_scrolled_window_set_policy, tk.gtk);
  RESOLVE(gtk_scrolled_window_set_propagate_natural_width, tk.gtk);
  RESOLVE(gtk_scrolled_window_set_propagate_natural_height, tk.gtk);
  RESOLVE(gtk_scrolled_window_get_hadjustment, tk.gtk);
  RESOLVE(gtk_scrolled_window_get_vadjustment, tk.gtk);
  RESOLVE(gtk_adjustment_set_value, tk.gtk);
  RESOLVE(gtk_widget_set_size_request, tk.gtk);
  RESOLVE(gtk_widget_show_all, tk.gtk);
  RESOLVE(gtk_widget_hide, tk.gtk);
  RESOLVE(gtk_widget_destroy, tk.gtk);
  RESOLVE(gtk_widget_get_window, tk.gtk);
  RESOLVE(gtk_widget_shape_combine_region, tk.gtk);
  RESOLVE(gtk_widget_set_visual, tk.gtk);
  RESOLVE(gdk_window_resize, tk.gtk);
  RESOLVE(gdk_window_raise, tk.gtk);
  RESOLVE(gdk_screen_get_default, tk.gtk);
  RESOLVE(gdk_screen_get_rgba_visual, tk.gtk);
  RESOLVE(webkit_web_view_new, tk.webkit);
  RESOLVE(webkit_web_view_load_uri, tk.webkit);
  RESOLVE(webkit_web_view_load_html, tk.webkit);
  RESOLVE(webkit_web_view_get_settings, tk.webkit);
  RESOLVE(webkit_settings_set_enable_javascript, tk.webkit);
  RESOLVE(webkit_web_view_set_zoom_level, tk.webkit);
  RESOLVE(webkit_web_view_set_background_color, tk.webkit);
  RESOLVE(webkit_web_view_is_loading, tk.webkit);
  RESOLVE(cairo_region_create, tk.cairo);
  RESOLVE(cairo_region_union_rectangle, tk.cairo);
  RESOLVE(cairo_region_destroy, tk.cairo);
#undef RESOLVE
  // The sandbox symbols, and the gap each missing one leaves. `g_signal_connect_data`
  // is GObject's, reached through the default search because GTK was opened with
  // RTLD_GLOBAL and its dependency is therefore already loaded.
  RESOLVE_OPTIONAL(webkit_web_view_new_with_context, tk.webkit, "webkit_web_view_new_with_context");
  RESOLVE_OPTIONAL(webkit_web_context_new_with_website_data_manager, tk.webkit,
                   "webkit_web_context_new_with_website_data_manager");
  RESOLVE_OPTIONAL(webkit_website_data_manager_new_ephemeral, tk.webkit,
                   "webkit_website_data_manager_new_ephemeral");
  RESOLVE_OPTIONAL(webkit_settings_set_allow_file_access_from_file_urls, tk.webkit,
                   "webkit_settings_set_allow_file_access_from_file_urls");
  RESOLVE_OPTIONAL(webkit_settings_set_allow_universal_access_from_file_urls, tk.webkit,
                   "webkit_settings_set_allow_universal_access_from_file_urls");
  RESOLVE_OPTIONAL(webkit_settings_set_enable_developer_extras, tk.webkit,
                   "webkit_settings_set_enable_developer_extras");
  RESOLVE_OPTIONAL(webkit_script_dialog_close, tk.webkit, "webkit_script_dialog_close");
  RESOLVE_OPTIONAL(g_signal_connect_data, RTLD_DEFAULT, "g_signal_connect_data");
#undef RESOLVE_OPTIONAL
  if (tk.webkit_settings_set_allow_file_access_from_file_urls == NULL ||
      tk.webkit_settings_set_allow_universal_access_from_file_urls == NULL) {
    add_sandbox_gap("files");
  }
  if (tk.g_signal_connect_data == NULL || tk.webkit_script_dialog_close == NULL) {
    add_sandbox_gap("dialogs");
  }
  if (tk.webkit_website_data_manager_new_ephemeral == NULL ||
      tk.webkit_web_context_new_with_website_data_manager == NULL ||
      tk.webkit_web_view_new_with_context == NULL) {
    add_sandbox_gap("storage");
  }
  if (tk.webkit_settings_set_enable_developer_extras == NULL) add_sandbox_gap("ui");
  int argc = 0;
  char** argv = NULL;
  if (!tk.gtk_init_check(&argc, &argv)) {
    snprintf(g_reason, sizeof(g_reason), "the page engine could not start GTK3 on display '%s'",
             display);
    return 0;
  }
  g_toolkit_state = 1;
  g_reason[0] = '\0';
  return 1;
}

// A rounded rectangle as a cairo region: one full-width band in the middle and
// two rows of bands per corner. The engine has no cairo path API here because a
// window shape is a region, not a drawing.
static CairoRegion* rounded_region(int w, int h, int radius) {
  CairoRegion* region = tk.cairo_region_create();
  if (region == NULL) return NULL;
  if (radius <= 0 || radius * 2 > w || radius * 2 > h) {
    CairoRectCompat whole = {0, 0, w, h};
    tk.cairo_region_union_rectangle(region, &whole);
    return region;
  }
  CairoRectCompat middle = {0, radius, w, h - radius * 2};
  tk.cairo_region_union_rectangle(region, &middle);
  for (int row = 0; row < radius; row++) {
    double dy = (double)radius - (double)row - 0.5;
    double dx = (double)radius - sqrt((double)radius * (double)radius - dy * dy);
    int inset = (int)(dx + 0.5);
    if (inset > radius) inset = radius;
    CairoRectCompat top = {inset, row, w - inset * 2, 1};
    CairoRectCompat bottom = {inset, h - 1 - row, w - inset * 2, 1};
    tk.cairo_region_union_rectangle(region, &top);
    tk.cairo_region_union_rectangle(region, &bottom);
  }
  return region;
}

int oskel_webview_available(void) { return toolkit_init(); }

const char* oskel_webview_reason(void) {
  if (g_toolkit_state == 0) (void)toolkit_init();
  return g_reason;
}

const char* oskel_webview_sandbox_gaps(void) {
  if (g_toolkit_state == 0) (void)toolkit_init();
  return g_sandbox_gaps;
}

int oskel_webview_open(void* native_window, int kind) {
  trace("open: kind=%d window=%p", kind, native_window);
  if (g_open) return 1;
  if (kind != OSKEL_WEBVIEW_WINDOW_X11) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs an X11 window (this SDL driver does not provide one)");
    return 0;
  }
  g_parent = (unsigned long)(size_t)native_window;
  if (g_parent == 0) {
    set_text(g_reason, sizeof(g_reason), "the window has no X11 handle");
    return 0;
  }
  if (!toolkit_init()) return 0;
  g_open = 1;
  return 1;
}

OskelWebview* oskel_webview_create(int sandbox) {
  if (!g_open && !toolkit_init()) return NULL;
  struct OskelWebview* view = (struct OskelWebview*)calloc(1, sizeof(*view));
  if (view == NULL) return NULL;
  view->sandbox = sandbox ? 1 : 0;
  view->window = tk.gtk_window_new(GTK_WINDOW_TOPLEVEL);
  tk.gtk_window_set_decorated((GtkWindow*)view->window, 0);
  tk.gtk_window_set_keep_above((GtkWindow*)view->window, 1);
  tk.gtk_window_set_skip_taskbar_hint((GtkWindow*)view->window, 1);
  tk.gtk_window_set_skip_pager_hint((GtkWindow*)view->window, 1);
  GdkScreen* screen = tk.gdk_screen_get_default();
  if (screen != NULL) {
    GdkVisual* visual = tk.gdk_screen_get_rgba_visual(screen);
    if (visual != NULL) tk.gtk_widget_set_visual(view->window, visual);
  }
  view->scrolled = tk.gtk_scrolled_window_new(NULL, NULL);
  tk.gtk_scrolled_window_set_policy((GtkScrolledWindow*)view->scrolled, GTK_POLICY_NEVER,
                                    GTK_POLICY_NEVER);
  tk.gtk_scrolled_window_set_propagate_natural_width((GtkScrolledWindow*)view->scrolled, 0);
  tk.gtk_scrolled_window_set_propagate_natural_height((GtkScrolledWindow*)view->scrolled, 0);
  tk.gtk_container_add((void*)view->window, view->scrolled);
  // A confined page gets the engine's ephemeral context, so nothing it stores
  // reaches the disk. The context has to be chosen when the view is built, which
  // is why the policy is an argument of `create` rather than a later setting.
  WebKitWebContext* context = view->sandbox ? sandbox_context() : NULL;
  view->view = context != NULL ? (GtkWidget*)tk.webkit_web_view_new_with_context(context)
                               : tk.webkit_web_view_new();
  tk.gtk_container_add((void*)view->scrolled, view->view);
  apply_sandbox_settings(view);
  if (view->sandbox) refuse_script_dialogs(view);
  view->source_mode = -1;
  view->zoom = 1.0;
  view->w = 1;
  view->h = 1;
  // A window without a maximum refuses to shrink below the page it holds, so
  // the visible rectangle could never crop it. `place` narrows this further.
  GdkGeometryCompat geometry;
  memset(&geometry, 0, sizeof(geometry));
  geometry.max_width = 1;
  geometry.max_height = 1;
  tk.gtk_window_set_geometry_hints((GtkWindow*)view->window, NULL, &geometry, GDK_HINT_MAX_SIZE);
  GdkWindow* gdk = tk.gtk_widget_get_window(view->window);
  if (gdk != NULL) tk.gdk_window_resize(gdk, 1, 1);
  view->next = g_list;
  g_list = view;
  g_views++;
  return view;
}

static void unlink_view(struct OskelWebview* view) {
  struct OskelWebview** cursor = &g_list;
  while (*cursor != NULL) {
    if (*cursor == view) {
      *cursor = view->next;
      return;
    }
    cursor = &(*cursor)->next;
  }
}

int oskel_webview_load(OskelWebview* view, const char* source, int mode, int scripts,
                       int transparent, double zoom) {
  if (view == NULL) return 0;
  const char* text = source != NULL ? source : "";
  int reload = view->source_mode != mode || view->source == NULL ||
               strcmp(view->source, text) != 0 || view->transparent != transparent ||
               view->zoom != zoom || view->scale != g_window_scale;
  WebKitWebView* web = (WebKitWebView*)view->view;
  // Script is a policy value that can change without a reload, so it is applied
  // on every call; the sandbox's own settings are part of the view and are
  // re-applied here only to keep one owner for them.
  view->scripts = scripts;
  apply_sandbox_settings(view);
  // WebKitGTK lays the page out in the window's own pixels and GTK here is not
  // told about the display scale, so the page zoom is what carries it.
  if (zoom > 0.0) tk.webkit_web_view_set_zoom_level(web, zoom * g_window_scale);
  GdkRGBACompat background = {1.0, 1.0, 1.0, transparent ? 0.0 : 1.0};
  tk.webkit_web_view_set_background_color(web, &background);
  view->transparent = transparent;
  view->zoom = zoom;
  view->scale = g_window_scale;
  if (!reload) return 0;
  free(view->source);
  view->source = (char*)malloc(strlen(text) + 1);
  if (view->source == NULL) return 0;
  strcpy(view->source, text);
  view->source_mode = mode;
  if (mode == 2) {
    tk.webkit_web_view_load_html(web, text, NULL);
  } else if (mode == 1 && strstr(text, "://") == NULL) {
    // A plain path is what the widget's `file` mode means; WebKit wants a URI.
    char absolute[PATH_MAX * 2];
    const char* path = text;
    if (text[0] != '/') {
      char cwd[PATH_MAX];
      if (getcwd(cwd, sizeof(cwd)) != NULL) {
        size_t cwd_length = strlen(cwd);
        size_t text_length = strlen(text);
        if (cwd_length + 1 + text_length < sizeof(absolute)) {
          memcpy(absolute, cwd, cwd_length);
          absolute[cwd_length] = '/';
          memcpy(absolute + cwd_length + 1, text, text_length + 1);
          path = absolute;
        }
      }
    }
    static const char kFileScheme[] = "file://";
    char uri[PATH_MAX * 2 + sizeof(kFileScheme)];
    size_t path_length = strlen(path);
    if (path_length + sizeof(kFileScheme) <= sizeof(uri)) {
      memcpy(uri, kFileScheme, sizeof(kFileScheme) - 1);
      memcpy(uri + sizeof(kFileScheme) - 1, path, path_length + 1);
      tk.webkit_web_view_load_uri(web, uri);
    } else {
      tk.webkit_web_view_load_uri(web, text);
    }
  } else {
    tk.webkit_web_view_load_uri(web, text);
  }
  g_loads++;
  return 1;
}

// Applies the crop: the page keeps its own box and the visible rectangle cuts
// it, so a scroll step never reflows the document.
static void apply_crop(struct OskelWebview* view) {
  GtkAdjustment* horizontal =
      tk.gtk_scrolled_window_get_hadjustment((GtkScrolledWindow*)view->scrolled);
  GtkAdjustment* vertical =
      tk.gtk_scrolled_window_get_vadjustment((GtkScrolledWindow*)view->scrolled);
  if (horizontal != NULL) {
    tk.gtk_adjustment_set_value(horizontal, (double)(view->content_x - view->x));
  }
  if (vertical != NULL) {
    tk.gtk_adjustment_set_value(vertical, (double)(view->content_y - view->y));
  }
}

void oskel_webview_place(OskelWebview* view, int x, int y, int w, int h, int content_w,
                         int content_h, int radius) {
  if (view == NULL) return;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (content_w < 1) content_w = 1;
  if (content_h < 1) content_h = 1;
  int moved = view->x != x || view->y != y;
  int resized = view->w != w || view->h != h;
  int content = view->content_w != content_w || view->content_h != content_h;
  view->x = x;
  view->y = y;
  view->w = w;
  view->h = h;
  view->content_w = content_w;
  view->content_h = content_h;
  GtkWindow* window = (GtkWindow*)view->window;
  if (resized) {
    GdkGeometryCompat geometry;
    memset(&geometry, 0, sizeof(geometry));
    geometry.max_width = w;
    geometry.max_height = h;
    tk.gtk_window_set_geometry_hints(window, NULL, &geometry, GDK_HINT_MAX_SIZE);
    tk.gtk_widget_set_size_request(view->scrolled, w, h);
    tk.gtk_window_resize(window, w, h);
    GdkWindow* gdk = tk.gtk_widget_get_window(view->window);
    if (gdk != NULL) tk.gdk_window_resize(gdk, w, h);
  }
  if (moved) tk.gtk_window_move(window, x, y);
  if (content) tk.gtk_widget_set_size_request(view->view, content_w, content_h);
  apply_crop(view);
  if (view->radius != radius || resized) {
    view->radius = radius;
    CairoRegion* region = rounded_region(w, h, radius);
    if (region != NULL) {
      tk.gtk_widget_shape_combine_region(view->window, region);
      tk.cairo_region_destroy(region);
    }
  }
  if (resized || moved) {
    GdkWindow* gdk = tk.gtk_widget_get_window(view->window);
    if (gdk != NULL) tk.gdk_window_raise(gdk);
  }
}

void oskel_webview_content(OskelWebview* view, int content_x, int content_y) {
  if (view == NULL) return;
  if (view->content_x == content_x && view->content_y == content_y) return;
  view->content_x = content_x;
  view->content_y = content_y;
  apply_crop(view);
}

void oskel_webview_show(OskelWebview* view, int shown) {
  if (view == NULL) return;
  if (view->shown == shown) return;
  view->shown = shown;
  if (shown) {
    tk.gtk_widget_show_all(view->window);
    GdkWindow* gdk = tk.gtk_widget_get_window(view->window);
    if (gdk != NULL) tk.gdk_window_raise(gdk);
  } else {
    tk.gtk_widget_hide(view->window);
  }
}

void oskel_webview_destroy(OskelWebview* view) {
  if (view == NULL) return;
  tk.gtk_widget_destroy(view->window);
  unlink_view(view);
  free(view->source);
  free(view);
  if (g_views > 0) g_views--;
}

void oskel_webview_pump(void) {
  if (!g_open) return;
  int guard = 0;
  while (tk.gtk_events_pending() && guard < 256) {
    tk.gtk_main_iteration_do(0);
    guard++;
  }
}

void oskel_webview_close(void) {
  while (g_list != NULL) oskel_webview_destroy(g_list);
  g_open = 0;
  g_parent = 0;
}

int oskel_webview_loading(void) {
  int loading = 0;
  for (struct OskelWebview* view = g_list; view != NULL; view = view->next) {
    if (tk.webkit_web_view_is_loading((WebKitWebView*)view->view)) loading++;
  }
  return loading;
}

#elif defined(_WIN32)

// --------------------------------------------------------------------------- Windows (WebView2)
//
// The engine is WebView2: the Evergreen runtime's loader, then the handful of
// COM interfaces the engine drives. The bridge is built without the WebView2
// SDK, so those interfaces are declared here; their member order is the
// declaration order of the published `WebView2.h`, and every index below is one
// the engine may call:
//
//   ICoreWebView2Environment     3 CreateCoreWebView2Controller
//   ICoreWebView2Controller      3 get_IsVisible    4 put_IsVisible
//                                5 get_Bounds        6 put_Bounds
//                                7 get_ZoomFactor    8 put_ZoomFactor
//                               24 Close            25 get_CoreWebView2
//   ICoreWebView2                3 get_Settings      5 Navigate
//                                6 NavigateToString 15 add_NavigationCompleted
//                               16 remove_NavigationCompleted
//   ICoreWebView2Settings        3 get_IsScriptEnabled     4 put_IsScriptEnabled
//                               10 put_IsStatusBarEnabled  12 put_AreDevToolsEnabled
//                               14 put_AreDefaultContextMenusEnabled
//
// A COM interface is only safe to call through the index it was published with,
// so that table is the contract: reading a slot the header does not name there
// is a crash in the window loop, not a compile error. Extending the engine means
// extending the table from the same header.
//
// The controller is a *child* of the frame's window, positioned in that window's
// client pixels. The page is laid out in the widget's own box and the visible
// rectangle clips it through the child window's region, which is what crops a
// scrolled page instead of reflowing it -- the same shape X11 gets from its
// scrolled window and Cocoa from its clipping container.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <objbase.h>

#include <stdarg.h>

// `OSKEL_WEBVIEW_TRACE=1` names every step on stderr. The window test captures
// stderr and prints it only when the run fails, so a COM call that faults reads
// as the step before it instead of "Access violation".
static int trace_enabled(void) {
  static int enabled = -1;
  if (enabled < 0) enabled = getenv("OSKEL_WEBVIEW_TRACE") != NULL ? 1 : 0;
  return enabled;
}

static void trace(const char* format, ...) {
  if (!trace_enabled()) return;
  va_list args;
  va_start(args, format);
  fputs("oskel webview: ", stderr);
  vfprintf(stderr, format, args);
  fputc('\n', stderr);
  va_end(args);
}

typedef struct ICoreWebView2 ICoreWebView2;
typedef struct ICoreWebView2Settings ICoreWebView2Settings;
typedef struct ICoreWebView2Controller ICoreWebView2Controller;
typedef struct ICoreWebView2Environment ICoreWebView2Environment;

/** `EventRegistrationToken`: one 64-bit value, passed and returned by value. */
typedef struct {
  __int64 value;
} EventRegistrationTokenCompat;

typedef struct ICoreWebView2Vtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(ICoreWebView2*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(ICoreWebView2*);
  ULONG(STDMETHODCALLTYPE* Release)(ICoreWebView2*);
  HRESULT(STDMETHODCALLTYPE* get_Settings)(ICoreWebView2*, ICoreWebView2Settings**);
  HRESULT(STDMETHODCALLTYPE* get_Source)(ICoreWebView2*, LPCWSTR*);
  HRESULT(STDMETHODCALLTYPE* Navigate)(ICoreWebView2*, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE* NavigateToString)(ICoreWebView2*, LPCWSTR);
  void* unused_navigation_starting[2];  // 7, 8
  void* unused_content_loading[2];      // 9, 10
  void* unused_source_changed[2];       // 11, 12
  void* unused_history_changed[2];      // 13, 14
  HRESULT(STDMETHODCALLTYPE* add_NavigationCompleted)(ICoreWebView2*, void*,
                                                      EventRegistrationTokenCompat*);
  HRESULT(STDMETHODCALLTYPE* remove_NavigationCompleted)(ICoreWebView2*,
                                                         EventRegistrationTokenCompat);
} ICoreWebView2Vtbl;

struct ICoreWebView2 {
  const ICoreWebView2Vtbl* vtbl;
};

typedef struct ICoreWebView2SettingsVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(ICoreWebView2Settings*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(ICoreWebView2Settings*);
  ULONG(STDMETHODCALLTYPE* Release)(ICoreWebView2Settings*);
  HRESULT(STDMETHODCALLTYPE* get_IsScriptEnabled)(ICoreWebView2Settings*, BOOL*);
  HRESULT(STDMETHODCALLTYPE* put_IsScriptEnabled)(ICoreWebView2Settings*, BOOL);
  void* unused_web_message[2];     // 5, 6
  void* unused_script_dialogs[3];  // 7, 8, 9
  HRESULT(STDMETHODCALLTYPE* put_IsStatusBarEnabled)(ICoreWebView2Settings*, BOOL);
  void* unused_11;  // 11
  HRESULT(STDMETHODCALLTYPE* put_AreDevToolsEnabled)(ICoreWebView2Settings*, BOOL);
  void* unused_13;  // 13
  HRESULT(STDMETHODCALLTYPE* put_AreDefaultContextMenusEnabled)(ICoreWebView2Settings*, BOOL);
} ICoreWebView2SettingsVtbl;

struct ICoreWebView2Settings {
  const ICoreWebView2SettingsVtbl* vtbl;
};

typedef struct ICoreWebView2ControllerVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(ICoreWebView2Controller*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(ICoreWebView2Controller*);
  ULONG(STDMETHODCALLTYPE* Release)(ICoreWebView2Controller*);
  HRESULT(STDMETHODCALLTYPE* get_IsVisible)(ICoreWebView2Controller*, BOOL*);
  HRESULT(STDMETHODCALLTYPE* put_IsVisible)(ICoreWebView2Controller*, BOOL);
  HRESULT(STDMETHODCALLTYPE* get_Bounds)(ICoreWebView2Controller*, RECT*);
  HRESULT(STDMETHODCALLTYPE* put_Bounds)(ICoreWebView2Controller*, RECT);
  HRESULT(STDMETHODCALLTYPE* get_ZoomFactor)(ICoreWebView2Controller*, double*);
  HRESULT(STDMETHODCALLTYPE* put_ZoomFactor)(ICoreWebView2Controller*, double);
  void* unused_zoom_to_parent[15];  // 9 .. 23
  HRESULT(STDMETHODCALLTYPE* Close)(ICoreWebView2Controller*);
  HRESULT(STDMETHODCALLTYPE* get_CoreWebView2)(ICoreWebView2Controller*, ICoreWebView2**);
} ICoreWebView2ControllerVtbl;

struct ICoreWebView2Controller {
  const ICoreWebView2ControllerVtbl* vtbl;
};

typedef struct ICoreWebView2EnvironmentVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(ICoreWebView2Environment*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(ICoreWebView2Environment*);
  ULONG(STDMETHODCALLTYPE* Release)(ICoreWebView2Environment*);
  HRESULT(STDMETHODCALLTYPE* CreateCoreWebView2Controller)(ICoreWebView2Environment*, HWND, void*);
} ICoreWebView2EnvironmentVtbl;

struct ICoreWebView2Environment {
  const ICoreWebView2EnvironmentVtbl* vtbl;
};

/** `IID_IUnknown`, spelled out because the engine does not link `uuid.lib`. */
static const GUID kIidUnknown = {
    0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

/** The Evergreen runtime's client key, which names the installed version. */
static const wchar_t kRuntimeClientKey[] =
    L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
    L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";

typedef HRESULT(STDMETHODCALLTYPE* CreateEnvironmentFn)(LPCWSTR browser_executable_folder,
                                                        LPCWSTR user_data_folder, void* options,
                                                        void* environment_created_handler);

// --- handler objects --------------------------------------------------------
//
// WebView2 reports both halves of starting up -- the environment and one
// controller -- through a COM callback, which is how an asynchronous API reaches
// a synchronous caller. Each handler is the four slots of its interface and
// lives on the stack of the call that waits for it: the runtime invokes it from
// the message pump that call runs itself, so it can never outlive the wait.

typedef struct EnvHandlerVtbl EnvHandlerVtbl;
typedef struct EnvHandler {
  const EnvHandlerVtbl* vtbl;
  LONG refs;
  HRESULT result;
  ICoreWebView2Environment* environment;
  volatile LONG* done;
} EnvHandler;

struct EnvHandlerVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(EnvHandler*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(EnvHandler*);
  ULONG(STDMETHODCALLTYPE* Release)(EnvHandler*);
  HRESULT(STDMETHODCALLTYPE* Invoke)(EnvHandler*, HRESULT, ICoreWebView2Environment*);
};

static HRESULT STDMETHODCALLTYPE env_handler_query(EnvHandler* self, const GUID* iid, void** out) {
  if (out == NULL) return E_POINTER;
  *out = NULL;
  if (iid != NULL && IsEqualGUID(iid, &kIidUnknown)) {
    *out = self;
    InterlockedIncrement(&self->refs);
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE env_handler_add_ref(EnvHandler* self) {
  return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE env_handler_release(EnvHandler* self) {
  return (ULONG)InterlockedDecrement(&self->refs);
}

static HRESULT STDMETHODCALLTYPE env_handler_invoke(EnvHandler* self, HRESULT result,
                                                    ICoreWebView2Environment* environment) {
  trace("environment callback: result=0x%08lx env=%p", (unsigned long)result,
        (void*)environment);
  self->result = result;
  // The argument is borrowed for the call: the runtime releases its reference
  // as soon as `Invoke` returns, so the reference this engine keeps is taken
  // here, where the pointer is still alive. Adding it up after the pump
  // dereferences freed memory -- an access violation before the first view.
  if (environment != NULL) environment->vtbl->AddRef(environment);
  self->environment = environment;
  if (self->done != NULL) *self->done = 1;
  return S_OK;
}

static const EnvHandlerVtbl kEnvHandlerVtbl = {env_handler_query, env_handler_add_ref,
                                               env_handler_release, env_handler_invoke};

typedef struct ControllerHandlerVtbl ControllerHandlerVtbl;
typedef struct ControllerHandler {
  const ControllerHandlerVtbl* vtbl;
  LONG refs;
  HRESULT result;
  ICoreWebView2Controller* controller;
  volatile LONG* done;
} ControllerHandler;

struct ControllerHandlerVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(ControllerHandler*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(ControllerHandler*);
  ULONG(STDMETHODCALLTYPE* Release)(ControllerHandler*);
  HRESULT(STDMETHODCALLTYPE* Invoke)(ControllerHandler*, HRESULT, ICoreWebView2Controller*);
};

static HRESULT STDMETHODCALLTYPE controller_handler_query(ControllerHandler* self, const GUID* iid,
                                                          void** out) {
  if (out == NULL) return E_POINTER;
  *out = NULL;
  if (iid != NULL && IsEqualGUID(iid, &kIidUnknown)) {
    *out = self;
    InterlockedIncrement(&self->refs);
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE controller_handler_add_ref(ControllerHandler* self) {
  return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE controller_handler_release(ControllerHandler* self) {
  return (ULONG)InterlockedDecrement(&self->refs);
}

static HRESULT STDMETHODCALLTYPE controller_handler_invoke(ControllerHandler* self, HRESULT result,
                                                           ICoreWebView2Controller* controller) {
  trace("controller callback: result=0x%08lx controller=%p", (unsigned long)result,
        (void*)controller);
  self->result = result;
  // Same ownership rule as the environment: `AddRef` inside the callback, not
  // after the wait that lets the runtime release the borrowed argument.
  if (controller != NULL) controller->vtbl->AddRef(controller);
  self->controller = controller;
  if (self->done != NULL) *self->done = 1;
  return S_OK;
}

static const ControllerHandlerVtbl kControllerHandlerVtbl = {
    controller_handler_query, controller_handler_add_ref, controller_handler_release,
    controller_handler_invoke};

typedef struct NavHandlerVtbl NavHandlerVtbl;
typedef struct NavHandler {
  const NavHandlerVtbl* vtbl;
  LONG refs;
  volatile LONG* pending;
} NavHandler;

struct NavHandlerVtbl {
  HRESULT(STDMETHODCALLTYPE* QueryInterface)(NavHandler*, const GUID*, void**);
  ULONG(STDMETHODCALLTYPE* AddRef)(NavHandler*);
  ULONG(STDMETHODCALLTYPE* Release)(NavHandler*);
  HRESULT(STDMETHODCALLTYPE* Invoke)(NavHandler*, ICoreWebView2*, void*);
};

static HRESULT STDMETHODCALLTYPE nav_handler_query(NavHandler* self, const GUID* iid, void** out) {
  if (out == NULL) return E_POINTER;
  *out = NULL;
  if (iid != NULL && IsEqualGUID(iid, &kIidUnknown)) {
    *out = self;
    InterlockedIncrement(&self->refs);
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE nav_handler_add_ref(NavHandler* self) {
  return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE nav_handler_release(NavHandler* self) {
  return (ULONG)InterlockedDecrement(&self->refs);
}

static HRESULT STDMETHODCALLTYPE nav_handler_invoke(NavHandler* self, ICoreWebView2* sender,
                                                    void* args) {
  (void)sender;
  (void)args;  // the completion arguments are not needed: a page that failed still finished
  if (self->pending != NULL && *self->pending > 0) *self->pending = *self->pending - 1;
  return S_OK;
}

static const NavHandlerVtbl kNavHandlerVtbl = {nav_handler_query, nav_handler_add_ref,
                                               nav_handler_release, nav_handler_invoke};

// --- the engine -------------------------------------------------------------

static HMODULE g_loader = NULL;
static CreateEnvironmentFn g_create_environment = NULL;
static ICoreWebView2Environment* g_environment = NULL;
static int g_com = 0;

struct OskelWebview {
  ICoreWebView2Controller* controller;
  ICoreWebView2* webview;
  ICoreWebView2Settings* settings;
  HWND child;  // the controller's own window, which the crop is a region of
  NavHandler nav;
  EventRegistrationTokenCompat token;
  int source_mode;  // -1 until a page is loaded
  char* source;
  // Recorded, not read: this backend's confinement is the settings above, which
  // do not depend on the policy, and the guarantees it cannot give are the
  // constant `kSandboxGaps`. The field keeps the three backends one shape.
  int sandbox;
  int scripts;
  int transparent;
  double zoom;
  int x, y, w, h;  // client pixels
  int content_x, content_y, content_w, content_h;
  int radius;
  int shown;
  volatile LONG pending;  // navigations still running
  struct OskelWebview* next;
};

// What this backend cannot confine. WebView2 has no file-access setting on the
// settings interface this bridge drives, its user data folder is fixed when the
// environment is created (one per process), and the vtable slot that turns
// script dialogs off is not pinned by a header this file ships -- reading a slot
// the published `WebView2.h` does not name there is a crash, not a compile
// error. The three are reported rather than claimed.
static const char kSandboxGaps[] = "dialogs,files,storage";

const char* oskel_webview_sandbox_gaps(void) { return kSandboxGaps; }

static struct OskelWebview* g_list = NULL;
static HWND g_parent = NULL;
static int g_open = 0;

static wchar_t* widen(const char* utf8) {
  if (utf8 == NULL) return NULL;
  int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
  if (length <= 0) return NULL;
  wchar_t* wide = (wchar_t*)malloc((size_t)length * sizeof(wchar_t));
  if (wide == NULL) return NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, length) <= 0) {
    free(wide);
    return NULL;
  }
  return wide;
}

// Waits for a handler to fire, pumping the messages the runtime needs to get
// there. Creation is asynchronous by design; the alternative is a view that is
// not ready when the frame after it asks where to place it.
static int pump_until(volatile LONG* done, DWORD timeout_ms) {
  DWORD start = GetTickCount();
  for (;;) {
    MSG message;
    int pumped = 0;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
      pumped = 1;
    }
    if (done != NULL && *done != 0) return 1;
    if (GetTickCount() - start > timeout_ms) return 0;
    if (!pumped) Sleep(1);
  }
}

static void pump_messages(void) {
  MSG message;
  int guard = 0;
  while (guard < 256 && PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
    guard++;
  }
}

// The Evergreen runtime installs its loader under its own version directory and
// no copy is on `PATH`, so a machine that has the runtime but not a copy of the
// loader beside the program can still embed a page. Reading the version out of
// the runtime's client key is how the loader is found without shipping it.
static HMODULE load_loader_from_runtime(void) {
  HKEY key = NULL;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRuntimeClientKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return NULL;
  }
  wchar_t version[64];
  DWORD size = (DWORD)sizeof(version);
  DWORD kind = 0;
  LONG status = RegQueryValueExW(key, L"pv", NULL, &kind, (LPBYTE)version, &size);
  RegCloseKey(key);
  if (status != ERROR_SUCCESS || kind != REG_SZ || size < 2) return NULL;
  version[(size / sizeof(wchar_t)) - 1] = L'\0';
  wchar_t base[MAX_PATH];
  DWORD length = GetEnvironmentVariableW(L"ProgramFiles(x86)", base, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    length = GetEnvironmentVariableW(L"ProgramFiles", base, MAX_PATH);
  }
  if (length == 0 || length >= MAX_PATH) return NULL;
  wchar_t path[MAX_PATH * 2];
  swprintf(path, MAX_PATH * 2,
           L"%s\\Microsoft\\EdgeWebView\\Application\\%s\\EBWebView\\x64\\WebView2Loader.dll", base,
           version);
  return LoadLibraryW(path);
}

static int load_loader(void) {
  if (g_create_environment != NULL) return 1;
  trace("loader: not loaded yet");
  HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
  if (loader == NULL) loader = load_loader_from_runtime();
  if (loader == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs the WebView2 runtime (WebView2Loader.dll was not found)");
    return 0;
  }
  g_create_environment = (CreateEnvironmentFn)(void*)GetProcAddress(
      loader, "CreateCoreWebView2EnvironmentWithOptions");
  if (g_create_environment == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs the WebView2 runtime (its loader has no environment entry "
             "point)");
    return 0;
  }
  g_loader = loader;
  trace("loader: %p", (void*)loader);
  g_reason[0] = '\0';
  return 1;
}

// A controller's own window is what the crop is a region of, and COM exposes no
// handle for it: it is the child of the frame's window that was not there before
// the controller was created. Thirty-two is more siblings than a window with one
// canvas and its pages has.
#define kMaxChildren 32

static int snapshot_children(HWND parent, HWND* children, int capacity) {
  int count = 0;
  HWND child = NULL;
  while (count < capacity && (child = FindWindowExW(parent, child, NULL, NULL)) != NULL) {
    children[count++] = child;
  }
  return count;
}

static HWND find_new_child(HWND parent, const HWND* before, int before_count) {
  HWND child = NULL;
  while ((child = FindWindowExW(parent, child, NULL, NULL)) != NULL) {
    int known = 0;
    for (int i = 0; i < before_count; i++) {
      if (before[i] == child) {
        known = 1;
        break;
      }
    }
    if (!known) return child;
  }
  return NULL;
}

static int ensure_environment(void) {
  if (g_environment != NULL) return 1;
  if (!load_loader()) return 0;
  if (!g_com) {
    // SDL may already have initialized COM on this thread; a call that says so
    // is not a failure.
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    g_com = 1;
  }
  wchar_t folder[MAX_PATH];
  DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
  if (length == 0 || length >= MAX_PATH)
    length = GetEnvironmentVariableW(L"TEMP", folder, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    set_text(g_reason, sizeof(g_reason), "the page engine needs a writable user-data folder");
    return 0;
  }
  wchar_t root[MAX_PATH * 2];
  swprintf(root, MAX_PATH * 2, L"%s\\oskel", folder);
  CreateDirectoryW(root, NULL);
  wchar_t data[MAX_PATH * 2];
  swprintf(data, MAX_PATH * 2, L"%s\\webview", root);
  CreateDirectoryW(data, NULL);
  volatile LONG done = 0;
  EnvHandler handler;
  memset(&handler, 0, sizeof(handler));
  handler.vtbl = &kEnvHandlerVtbl;
  handler.refs = 1;
  handler.done = &done;
  trace("environment: creating under '%ls'", data);
  HRESULT status = g_create_environment(NULL, data, NULL, &handler);
  trace("environment: create answered 0x%08lx", (unsigned long)status);
  if (FAILED(status)) {
    snprintf(g_reason, sizeof(g_reason), "the page engine could not start WebView2 (0x%08lx)",
             (unsigned long)status);
    return 0;
  }
  trace("environment: pump done=%ld result=0x%08lx env=%p", (long)done,
        (unsigned long)handler.result, (void*)handler.environment);
  if (!pump_until(&done, 20000) || handler.environment == NULL) {
    set_text(g_reason, sizeof(g_reason), "the page engine timed out starting WebView2");
    return 0;
  }
  g_environment = handler.environment;
  g_reason[0] = '\0';
  return 1;
}

int oskel_webview_available(void) { return load_loader(); }

const char* oskel_webview_reason(void) {
  if (g_environment == NULL) (void)load_loader();
  return g_reason;
}

int oskel_webview_open(void* native_window, int kind) {
  trace("open: kind=%d window=%p", kind, native_window);
  if (g_open) return 1;
  if (kind != OSKEL_WEBVIEW_WINDOW_WIN32) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs a Win32 window (this SDL driver does not provide one)");
    return 0;
  }
  g_parent = (HWND)native_window;
  if (g_parent == NULL) {
    set_text(g_reason, sizeof(g_reason), "the window has no Win32 handle");
    return 0;
  }
  if (!ensure_environment()) return 0;
  trace("open: attached to %p", (void*)g_parent);
  g_open = 1;
  return 1;
}

OskelWebview* oskel_webview_create(int sandbox) {
  trace("create: sandbox=%d parent=%p", sandbox, (void*)g_parent);
  if (!g_open) return NULL;  // a controller is a child window: there is no view without one
  struct OskelWebview* view = (struct OskelWebview*)calloc(1, sizeof(*view));
  if (view == NULL) return NULL;
  view->sandbox = sandbox ? 1 : 0;
  HWND before[kMaxChildren];
  int before_count = snapshot_children(g_parent, before, kMaxChildren);
  volatile LONG done = 0;
  ControllerHandler handler;
  memset(&handler, 0, sizeof(handler));
  handler.vtbl = &kControllerHandlerVtbl;
  handler.refs = 1;
  handler.done = &done;
  HRESULT status =
      g_environment->vtbl->CreateCoreWebView2Controller(g_environment, g_parent, &handler);
  trace("create: controller answered 0x%08lx", (unsigned long)status);
  int pumped = pump_until(&done, 20000);
  trace("create: pump=%d done=%ld controller=%p", pumped, (long)done, (void*)handler.controller);
  if (FAILED(status) || !pumped || handler.controller == NULL) {
    snprintf(g_error, sizeof(g_error),
             "the page engine could not create a WebView2 controller (0x%08lx)",
             (unsigned long)status);
    free(view);
    return NULL;
  }
  view->controller = handler.controller;
  trace("create: controller=%p", (void*)view->controller);
  if (FAILED(view->controller->vtbl->get_CoreWebView2(view->controller, &view->webview)) ||
      view->webview == NULL) {
    view->controller->vtbl->Close(view->controller);
    view->controller->vtbl->Release(view->controller);
    free(view);
    return NULL;
  }
  if (SUCCEEDED(view->webview->vtbl->get_Settings(view->webview, &view->settings)) &&
      view->settings != NULL) {
    // Script is off until a load says otherwise: the widget's own default is
    // "no script", so a page must never start with it on.
    view->settings->vtbl->put_IsScriptEnabled(view->settings, FALSE);
    view->settings->vtbl->put_IsStatusBarEnabled(view->settings, FALSE);
    view->settings->vtbl->put_AreDevToolsEnabled(view->settings, FALSE);
    view->settings->vtbl->put_AreDefaultContextMenusEnabled(view->settings, FALSE);
  }
  view->nav.vtbl = &kNavHandlerVtbl;
  view->nav.refs = 1;
  view->nav.pending = &view->pending;
  view->token.value = 0;
  (void)view->webview->vtbl->add_NavigationCompleted(view->webview, &view->nav, &view->token);
  (void)view->controller->vtbl->put_IsVisible(view->controller, FALSE);
  view->child = find_new_child(g_parent, before, before_count);
  view->source_mode = -1;
  view->zoom = 1.0;
  view->w = 1;
  view->h = 1;
  view->next = g_list;
  g_list = view;
  g_views++;
  return view;
}

int oskel_webview_load(OskelWebview* view, const char* source, int mode, int scripts,
                       int transparent, double zoom) {
  if (view == NULL || view->webview == NULL) return 0;
  const char* text = source != NULL ? source : "";
  int reload = view->source_mode != mode || view->source == NULL ||
               strcmp(view->source, text) != 0 || view->transparent != transparent;
  if (view->settings != NULL) {
    (void)view->settings->vtbl->put_IsScriptEnabled(view->settings, scripts ? TRUE : FALSE);
  }
  if (zoom > 0.0) (void)view->controller->vtbl->put_ZoomFactor(view->controller, zoom);
  view->scripts = scripts;
  // WebView2 paints the page over an opaque surface and offers no way to make
  // it transparent without the newer controller interface, so the policy is
  // recorded and the frame behind the page is what shows through nowhere.
  view->transparent = transparent;
  view->zoom = zoom;
  if (!reload) return 0;
  char* copy = (char*)malloc(strlen(text) + 1);
  if (copy == NULL) return 0;
  strcpy(copy, text);
  free(view->source);
  view->source = copy;
  view->source_mode = mode;
  wchar_t* wide = NULL;
  if (mode == 1 && strstr(text, "://") == NULL) {
    // A plain path is what the widget's `file` mode means; WebView2 wants a URI
    // with forward slashes.
    size_t length = strlen(text);
    const size_t prefix = sizeof("file:///") - 1;
    char* uri = (char*)malloc(length + prefix + 1);
    if (uri != NULL) {
      memcpy(uri, "file:///", prefix);
      for (size_t i = 0; i <= length; i++) uri[prefix + i] = text[i] == '\\' ? '/' : text[i];
      wide = widen(uri);
      free(uri);
    }
  } else {
    wide = widen(text);
  }
  view->pending = view->pending + 1;
  HRESULT status;
  if (mode == 2) {
    status = view->webview->vtbl->NavigateToString(view->webview, wide != NULL ? wide : L"");
  } else {
    status = view->webview->vtbl->Navigate(view->webview, wide != NULL ? wide : L"");
  }
  free(wide);
  if (FAILED(status)) {
    if (view->pending > 0) view->pending = view->pending - 1;
    snprintf(g_error, sizeof(g_error), "the page engine could not load '%.200s'", text);
    return 0;
  }
  g_loads++;
  return 1;
}

// The controller is the widget's own box; the visible rectangle is a window
// region over it, which crops a scrolled page instead of reflowing it.
static void apply_bounds(struct OskelWebview* view) {
  if (view->controller == NULL) return;
  RECT bounds;
  bounds.left = view->content_x;
  bounds.top = view->content_y;
  bounds.right = view->content_x + view->content_w;
  bounds.bottom = view->content_y + view->content_h;
  (void)view->controller->vtbl->put_Bounds(view->controller, bounds);
  if (view->child == NULL) return;
  int left = view->x - view->content_x;
  int top = view->y - view->content_y;
  HRGN region = CreateRoundRectRgn(left, top, left + view->w, top + view->h, view->radius * 2,
                                   view->radius * 2);
  if (region == NULL) return;
  if (SetWindowRgn(view->child, region, TRUE) == 0) DeleteObject(region);
}

void oskel_webview_place(OskelWebview* view, int x, int y, int w, int h, int content_w,
                         int content_h, int radius) {
  if (view == NULL || view->controller == NULL) return;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (content_w < 1) content_w = 1;
  if (content_h < 1) content_h = 1;
  // The caller works in screen pixels because X11 needs them; this view is a
  // child of the frame's window, so everything is relative to that window.
  view->x = x - g_window_origin_x;
  view->y = y - g_window_origin_y;
  view->w = w;
  view->h = h;
  view->content_w = content_w;
  view->content_h = content_h;
  view->radius = radius;
  apply_bounds(view);
}

void oskel_webview_content(OskelWebview* view, int content_x, int content_y) {
  if (view == NULL || view->controller == NULL) return;
  int left = content_x - g_window_origin_x;
  int top = content_y - g_window_origin_y;
  if (view->content_x == left && view->content_y == top) return;
  view->content_x = left;
  view->content_y = top;
  apply_bounds(view);
}

void oskel_webview_show(OskelWebview* view, int shown) {
  if (view == NULL || view->controller == NULL) return;
  view->shown = shown;
  (void)view->controller->vtbl->put_IsVisible(view->controller, shown ? TRUE : FALSE);
  if (shown && view->child != NULL) ShowWindow(view->child, SW_SHOW);
}

void oskel_webview_destroy(OskelWebview* view) {
  if (view == NULL) return;
  if (view->webview != NULL) {
    (void)view->webview->vtbl->remove_NavigationCompleted(view->webview, view->token);
    (void)view->webview->vtbl->Release(view->webview);
  }
  if (view->settings != NULL) (void)view->settings->vtbl->Release(view->settings);
  if (view->controller != NULL) {
    (void)view->controller->vtbl->Close(view->controller);
    (void)view->controller->vtbl->Release(view->controller);
  }
  struct OskelWebview** cursor = &g_list;
  while (*cursor != NULL) {
    if (*cursor == view) {
      *cursor = view->next;
      break;
    }
    cursor = &(*cursor)->next;
  }
  free(view->source);
  free(view);
  if (g_views > 0) g_views--;
}

void oskel_webview_pump(void) {
  if (!g_open) return;
  pump_messages();
}

void oskel_webview_close(void) {
  while (g_list != NULL) oskel_webview_destroy(g_list);
  if (g_environment != NULL) {
    (void)g_environment->vtbl->Release(g_environment);
    g_environment = NULL;
  }
  g_open = 0;
  g_parent = NULL;
}

int oskel_webview_loading(void) {
  int loading = 0;
  for (struct OskelWebview* view = g_list; view != NULL; view = view->next) {
    if (view->pending != 0) loading++;
  }
  return loading;
}

#else

// --------------------------------------------------------------------------- macOS (WKWebView)
//
// The engine is WKWebView, driven through the Objective-C runtime: the bridge is
// C, compiled without an Objective-C compiler and without the SDK's headers, so
// every message it sends is `objc_msgSend` cast to the signature of the method it
// names, and every class is looked up by name. A wrong cast is a crash in the
// window loop rather than a compile error, which is why the selectors below are
// the documented ones and why each is sent with the argument layout the method
// declares.
//
// The view is a child of the window's content view, so the page floats above the
// canvas exactly as the other backends' views do. `NSView` clips its subviews to
// its own bounds, so a container view with the visible rectangle's frame holds a
// web view with the widget's own box: a scrolled page is cropped, never
// reflowed. Frames are in points with the origin at the bottom-left, so a
// rectangle in the window's pixels is divided by the pixel ratio and its
// vertical position is measured from the bottom.

#include <dlfcn.h>

typedef void* ObjcId;
typedef void* ObjcSel;

/** `NSRect`/`CGRect` on a 64-bit target: four doubles, origin first. */
typedef struct {
  double x;
  double y;
  double width;
  double height;
} ObjcRect;

// `objc_msgSend` is one symbol with no prototype that C can express; each
// message is sent through the cast of the signature it has.
typedef ObjcId (*MsgSendId)(ObjcId, ObjcSel);
typedef ObjcId (*MsgSendIdId)(ObjcId, ObjcSel, ObjcId);
typedef ObjcId (*MsgSendIdRectId)(ObjcId, ObjcSel, ObjcRect, ObjcId);
typedef ObjcId (*MsgSendIdRect)(ObjcId, ObjcSel, ObjcRect);
typedef ObjcId (*MsgSendIdBool)(ObjcId, ObjcSel, signed char);
typedef ObjcId (*MsgSendIdSel)(ObjcId, ObjcSel, ObjcSel);
typedef void (*MsgSendVoid)(ObjcId, ObjcSel);
typedef void (*MsgSendVoidId)(ObjcId, ObjcSel, ObjcId);
typedef void (*MsgSendVoidIdId)(ObjcId, ObjcSel, ObjcId, ObjcId);
typedef void (*MsgSendVoidRect)(ObjcId, ObjcSel, ObjcRect);
typedef void (*MsgSendVoidBool)(ObjcId, ObjcSel, signed char);
typedef void (*MsgSendVoidDouble)(ObjcId, ObjcSel, double);
typedef void (*MsgSendVoidUlong)(ObjcId, ObjcSel, unsigned long);
typedef signed char (*MsgSendBool)(ObjcId, ObjcSel);
typedef signed char (*MsgSendBoolSel)(ObjcId, ObjcSel, ObjcSel);

struct Runtime {
  void* webkit;
  ObjcId (*get_class)(const char* name);
  ObjcSel (*sel)(const char* name);
  MsgSendId id;
  MsgSendIdId id_id;
  MsgSendIdRectId id_rect_id;
  MsgSendIdRect id_rect;
  MsgSendIdBool id_bool;
  MsgSendIdSel id_sel;
  MsgSendVoid void_none;
  MsgSendVoidId void_id;
  MsgSendVoidIdId void_id_id;
  MsgSendVoidRect void_rect;
  MsgSendVoidBool void_bool;
  MsgSendVoidDouble void_double;
  MsgSendVoidUlong void_ulong;
  MsgSendBool bool_none;
  MsgSendBoolSel bool_sel;
  void* (*pool_push)(void);
  void (*pool_pop)(void* pool);
};

static struct Runtime rt;
static int g_runtime_state = 0;  // 0 unknown, 1 ready, -1 unavailable
static ObjcId g_window = NULL;
static int g_open = 0;

struct OskelWebview {
  ObjcId container;  // the visible rectangle: it clips the page
  ObjcId view;       // the WKWebView, laid out in the widget's own box
  int source_mode;   // -1 until a page is loaded
  char* source;
  int sandbox;
  int scripts;
  int transparent;
  double zoom;
  int x, y, w, h;  // client pixels
  int content_x, content_y, content_w, content_h;
  int radius;
  int shown;
  struct OskelWebview* next;
};

// WKWebView gives every guarantee the contract names: `javaScriptEnabled` and a
// non-persistent data store for script and storage, no `WKUIDelegate` for
// dialogs, and a scoped `allowingReadAccessToURL:` for files. The one way it can
// lose the storage half is a system whose WebKit has no `WKWebsiteDataStore`,
// which is why the probe is not a constant.
static const char* g_sandbox_gaps = "";

static int runtime_init(void);

const char* oskel_webview_sandbox_gaps(void) {
  if (g_runtime_state == 0) (void)runtime_init();
  return g_sandbox_gaps;
}

static struct OskelWebview* g_list = NULL;

static int runtime_init(void) {
  if (g_runtime_state != 0) return g_runtime_state == 1;
  g_runtime_state = -1;
  rt.webkit = dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW | RTLD_GLOBAL);
  if (rt.webkit == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs WebKit (the WebKit framework did not load)");
    return 0;
  }
#define RESOLVE(field, name)                                                                    \
  do {                                                                                          \
    *(void**)(&rt.field) = dlsym(RTLD_DEFAULT, name);                                           \
    if (rt.field == NULL) {                                                                     \
      snprintf(g_reason, sizeof(g_reason), "the page engine is missing the symbol '%s'", name); \
      return 0;                                                                                 \
    }                                                                                           \
  } while (0)
  RESOLVE(get_class, "objc_getClass");
  RESOLVE(sel, "sel_registerName");
  RESOLVE(id, "objc_msgSend");
  RESOLVE(void_none, "objc_msgSend");
  RESOLVE(void_id, "objc_msgSend");
  RESOLVE(void_id_id, "objc_msgSend");
  RESOLVE(void_rect, "objc_msgSend");
  RESOLVE(void_bool, "objc_msgSend");
  RESOLVE(void_double, "objc_msgSend");
  RESOLVE(void_ulong, "objc_msgSend");
  RESOLVE(bool_none, "objc_msgSend");
  RESOLVE(bool_sel, "objc_msgSend");
  RESOLVE(id_id, "objc_msgSend");
  RESOLVE(id_rect_id, "objc_msgSend");
  RESOLVE(id_rect, "objc_msgSend");
  RESOLVE(id_bool, "objc_msgSend");
  RESOLVE(id_sel, "objc_msgSend");
  RESOLVE(pool_push, "objc_autoreleasePoolPush");
  RESOLVE(pool_pop, "objc_autoreleasePoolPop");
#undef RESOLVE
  if (rt.get_class("WKWebView") == NULL) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs WKWebView (this macOS is older than WebKit's embedding API)");
    return 0;
  }
  // Every guarantee but this one comes from a property `WKWebView` has always
  // had; a system without a data-store class can still embed a page, it just
  // cannot promise that nothing the page writes reaches the disk.
  if (rt.get_class("WKWebsiteDataStore") == NULL) g_sandbox_gaps = "storage";
  g_runtime_state = 1;
  g_reason[0] = '\0';
  return 1;
}

// A fresh string for a UTF-8 source, autoreleased by the pool `create_string`
// expects its caller to have pushed.
static ObjcId create_string(const char* utf8) {
  ObjcId cls = rt.get_class("NSString");
  return rt.id_id(cls, rt.sel("stringWithUTF8String:"), (ObjcId)utf8);
}

// The layout is the contract, so it is one function: the container is the
// visible rectangle, the page is the widget's own box inside it, and both are
// converted from the window's pixels to points with the origin at the bottom.
static void layout(struct OskelWebview* view) {
  if (view->container == NULL || view->view == NULL) return;
  double scale = g_window_scale > 0.0 ? g_window_scale : 1.0;
  double height = (double)g_window_height;
  ObjcRect container = {(double)view->x / scale,
                        (height - (double)view->y - (double)view->h) / scale,
                        (double)view->w / scale, (double)view->h / scale};
  rt.void_rect(view->container, rt.sel("setFrame:"), container);
  ObjcRect web = {
      (double)(view->content_x - view->x) / scale,
      ((double)view->h - (double)(view->content_y - view->y) - (double)view->content_h) / scale,
      (double)view->content_w / scale, (double)view->content_h / scale};
  rt.void_rect(view->view, rt.sel("setFrame:"), web);
  if (view->radius > 0) {
    ObjcId layer = rt.id(view->container, rt.sel("layer"));
    if (layer != NULL) {
      rt.void_double(layer, rt.sel("setCornerRadius:"), (double)view->radius / scale);
      rt.void_bool(layer, rt.sel("setMasksToBounds:"), 1);
    }
  }
}

int oskel_webview_available(void) { return runtime_init(); }

const char* oskel_webview_reason(void) {
  if (g_runtime_state == 0) (void)runtime_init();
  return g_reason;
}

int oskel_webview_open(void* native_window, int kind) {
  trace("open: kind=%d window=%p", kind, native_window);
  if (g_open) return 1;
  if (kind != OSKEL_WEBVIEW_WINDOW_COCOA) {
    set_text(g_reason, sizeof(g_reason),
             "the page engine needs a Cocoa window (this SDL driver does not provide one)");
    return 0;
  }
  g_window = (ObjcId)native_window;
  if (g_window == NULL) {
    set_text(g_reason, sizeof(g_reason), "the window has no Cocoa handle");
    return 0;
  }
  if (!runtime_init()) return 0;
  g_open = 1;
  return 1;
}

OskelWebview* oskel_webview_create(int sandbox) {
  if (!g_open) return NULL;  // a view is a subview: there is nothing to hold it without a window
  struct OskelWebview* view = (struct OskelWebview*)calloc(1, sizeof(*view));
  if (view == NULL) return NULL;
  view->sandbox = sandbox ? 1 : 0;
  ObjcId content = rt.id(g_window, rt.sel("contentView"));
  if (content == NULL) {
    free(view);
    return NULL;
  }
  void* pool = rt.pool_push();
  ObjcId config =
      rt.id(rt.id(rt.get_class("WKWebViewConfiguration"), rt.sel("alloc")), rt.sel("init"));
  if (config != NULL) {
    ObjcId preferences = rt.id(config, rt.sel("preferences"));
    if (preferences != NULL) {
      // `javaScriptEnabled` is the preference every macOS with WKWebView has.
      // The widget's own default is "no script", so a page never starts with it
      // on; `load` sets it from the program's policy.
      ObjcId number = rt.id_bool(rt.get_class("NSNumber"), rt.sel("numberWithBool:"), 0);
      rt.void_id_id(preferences, rt.sel("setValue:forKey:"), number,
                    create_string("javaScriptEnabled"));
    }
    if (view->sandbox) {
      // A confined page gets a non-persistent store, so nothing it writes
      // (cookies, local storage, cache) reaches the disk. The store has to be
      // chosen before the web view exists, which is why the policy is an
      // argument of `create` rather than a later setting.
      ObjcId store = rt.id(rt.get_class("WKWebsiteDataStore"), rt.sel("nonPersistentDataStore"));
      if (store != NULL) rt.void_id(config, rt.sel("setWebsiteDataStore:"), store);
    }
  }
  ObjcRect empty = {0.0, 0.0, 1.0, 1.0};
  view->container =
      rt.id_rect(rt.id(rt.get_class("NSView"), rt.sel("alloc")), rt.sel("initWithFrame:"), empty);
  view->view = rt.id_rect_id(rt.id(rt.get_class("WKWebView"), rt.sel("alloc")),
                             rt.sel("initWithFrame:configuration:"), empty, config);
  if (config != NULL) rt.void_none(config, rt.sel("release"));
  if (view->container == NULL || view->view == NULL) {
    if (view->container != NULL) rt.void_none(view->container, rt.sel("release"));
    if (view->view != NULL) rt.void_none(view->view, rt.sel("release"));
    rt.pool_pop(pool);
    free(view);
    return NULL;
  }
  // AppKit must not resize the page behind the engine's back.
  rt.void_ulong(view->container, rt.sel("setAutoresizingMask:"), 0);
  rt.void_ulong(view->view, rt.sel("setAutoresizingMask:"), 0);
  rt.void_bool(view->container, rt.sel("setHidden:"), 1);
  rt.void_id(view->container, rt.sel("addSubview:"), view->view);
  rt.void_id(content, rt.sel("addSubview:"), view->container);
  rt.void_bool(view->container, rt.sel("setWantsLayer:"), 1);
  rt.pool_pop(pool);
  view->source_mode = -1;
  view->zoom = 1.0;
  view->w = 1;
  view->h = 1;
  view->next = g_list;
  g_list = view;
  g_views++;
  return view;
}

int oskel_webview_load(OskelWebview* view, const char* source, int mode, int scripts,
                       int transparent, double zoom) {
  if (view == NULL || view->view == NULL) return 0;
  const char* text = source != NULL ? source : "";
  int reload = view->source_mode != mode || view->source == NULL ||
               strcmp(view->source, text) != 0 || view->transparent != transparent;
  if (reload) {
    char* copy = (char*)malloc(strlen(text) + 1);
    if (copy == NULL) return 0;
    strcpy(copy, text);
    free(view->source);
    view->source = copy;
    view->source_mode = mode;
  }
  view->scripts = scripts;
  view->transparent = transparent;
  view->zoom = zoom;
  void* pool = rt.pool_push();
  ObjcId preferences = rt.id(view->view, rt.sel("configuration"));
  if (preferences != NULL) preferences = rt.id(preferences, rt.sel("preferences"));
  if (preferences != NULL) {
    ObjcId number =
        rt.id_bool(rt.get_class("NSNumber"), rt.sel("numberWithBool:"), scripts ? 1 : 0);
    rt.void_id_id(preferences, rt.sel("setValue:forKey:"), number,
                  create_string("javaScriptEnabled"));
  }
  if (rt.bool_sel(view->view, rt.sel("respondsToSelector:"), rt.sel("setPageZoom:"))) {
    rt.void_double(view->view, rt.sel("setPageZoom:"), zoom > 0.0 ? zoom : 1.0);
  }
  if (rt.bool_sel(view->view, rt.sel("respondsToSelector:"), rt.sel("setDrawsBackground:"))) {
    ObjcId number =
        rt.id_bool(rt.get_class("NSNumber"), rt.sel("numberWithBool:"), transparent ? 0 : 1);
    rt.void_id_id(view->view, rt.sel("setValue:forKey:"), number, create_string("drawsBackground"));
  }
  if (reload) {
    ObjcId string = create_string(text);
    if (mode == 2) {
      rt.void_id_id(view->view, rt.sel("loadHTMLString:baseURL:"), string, NULL);
    } else if (mode == 1 && strstr(text, "://") == NULL) {
      // A plain path is what the widget's `file` mode means; WebKit reads it as
      // a file URL. Read access is the source's own directory and not the whole
      // disk: `allowingReadAccessToURL:@"/"` let a page read every file the user
      // can, which is the `files` guarantee the sandbox makes.
      ObjcId url = rt.id_id(rt.get_class("NSURL"), rt.sel("fileURLWithPath:"), string);
      if (url != NULL) {
        const char* slash = strrchr(text, '/');
        ObjcId base = create_string(slash != NULL ? text : ".");
        ObjcId parent =
            base != NULL ? rt.id(base, rt.sel("stringByDeletingLastPathComponent")) : NULL;
        ObjcId directory = parent != NULL
                               ? rt.id_id(rt.get_class("NSURL"), rt.sel("fileURLWithPath:"), parent)
                               : NULL;
        rt.void_id_id(view->view, rt.sel("loadFileURL:allowingReadAccessToURL:"), url,
                      directory != NULL ? directory : url);
      } else {
        snprintf(g_error, sizeof(g_error), "the page engine could not read '%.200s'", text);
      }
    } else {
      ObjcId url = rt.id_id(rt.get_class("NSURL"), rt.sel("URLWithString:"), string);
      if (url != NULL) {
        ObjcId allocated = rt.id(rt.get_class("NSURLRequest"), rt.sel("alloc"));
        ObjcId request = rt.id_id(allocated, rt.sel("initWithURL:"), url);
        if (request != NULL) {
          rt.void_id(view->view, rt.sel("loadRequest:"), request);
          rt.void_none(request, rt.sel("release"));
        }
      } else {
        snprintf(g_error, sizeof(g_error), "the page engine could not read the URL '%.200s'", text);
      }
    }
  }
  rt.pool_pop(pool);
  if (!reload) return 0;
  g_loads++;
  return 1;
}

void oskel_webview_place(OskelWebview* view, int x, int y, int w, int h, int content_w,
                         int content_h, int radius) {
  if (view == NULL) return;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (content_w < 1) content_w = 1;
  if (content_h < 1) content_h = 1;
  // The caller works in screen pixels because X11 needs them; this view is a
  // subview of the window's content view, in the window's own pixels.
  view->x = x - g_window_origin_x;
  view->y = y - g_window_origin_y;
  view->w = w;
  view->h = h;
  view->content_w = content_w;
  view->content_h = content_h;
  view->radius = radius;
  layout(view);
}

void oskel_webview_content(OskelWebview* view, int content_x, int content_y) {
  if (view == NULL) return;
  int left = content_x - g_window_origin_x;
  int top = content_y - g_window_origin_y;
  if (view->content_x == left && view->content_y == top) return;
  view->content_x = left;
  view->content_y = top;
  layout(view);
}

void oskel_webview_show(OskelWebview* view, int shown) {
  if (view == NULL || view->container == NULL) return;
  view->shown = shown;
  rt.void_bool(view->container, rt.sel("setHidden:"), shown ? 0 : 1);
}

void oskel_webview_destroy(OskelWebview* view) {
  if (view == NULL) return;
  if (view->view != NULL) rt.void_none(view->view, rt.sel("removeFromSuperview"));
  if (view->container != NULL) rt.void_none(view->container, rt.sel("removeFromSuperview"));
  if (view->view != NULL) rt.void_none(view->view, rt.sel("release"));
  if (view->container != NULL) rt.void_none(view->container, rt.sel("release"));
  struct OskelWebview** cursor = &g_list;
  while (*cursor != NULL) {
    if (*cursor == view) {
      *cursor = view->next;
      break;
    }
    cursor = &(*cursor)->next;
  }
  free(view->source);
  free(view);
  if (g_views > 0) g_views--;
}

void oskel_webview_pump(void) {
  if (!g_open || g_runtime_state != 1) return;
  // WebKit does its work on the main run loop, which SDL's event pump does not
  // run for us: one turn with no deadline is what lets a load start and finish.
  void* pool = rt.pool_push();
  ObjcId loop = rt.id(rt.get_class("NSRunLoop"), rt.sel("currentRunLoop"));
  ObjcId date = rt.id(rt.get_class("NSDate"), rt.sel("date"));
  if (loop != NULL && date != NULL) rt.void_id(loop, rt.sel("runUntilDate:"), date);
  rt.pool_pop(pool);
}

void oskel_webview_close(void) {
  while (g_list != NULL) oskel_webview_destroy(g_list);
  g_open = 0;
  g_window = NULL;
}

int oskel_webview_loading(void) {
  int loading = 0;
  for (struct OskelWebview* view = g_list; view != NULL; view = view->next) {
    if (view->view != NULL && rt.bool_none(view->view, rt.sel("isLoading"))) loading++;
  }
  return loading;
}

#endif
