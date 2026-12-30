#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/Xresource.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/shape.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

#define ICON_SIZE 16
#define MINIMIZED_WIDTH 160
#define MIN_CLIENT_WIDTH 100
#define MIN_CLIENT_HEIGHT 50
#define MAX_CLIENTS 512
#define TOP_GRIP 4
#define CORNER_GRIP 16
#define DEFAULT_FONT "sans-serif:size=10"

enum { MODE_NORMAL, MODE_MAXIMIZED, MODE_FULLSCREEN };

enum { EDGE_LEFT = 1, EDGE_RIGHT = 2, EDGE_TOP = 4, EDGE_BOTTOM = 8 };

enum { BUTTON_NONE, BUTTON_MINIMIZE, BUTTON_MAXIMIZE, BUTTON_CLOSE };

enum { STATE_REMOVE, STATE_ADD, STATE_TOGGLE };

#define ATOM_LIST \
X(WM_STATE) \
X(WM_CHANGE_STATE) \
X(WM_DELETE_WINDOW) \
X(WM_PROTOCOLS) \
X(WM_TAKE_FOCUS) \
X(UTF8_STRING) \
X(_MOTIF_WM_HINTS) \
X(_NET_SUPPORTED) \
X(_NET_SUPPORTING_WM_CHECK) \
X(_NET_WM_NAME) \
X(_NET_WM_ICON) \
X(_NET_CLIENT_LIST) \
X(_NET_ACTIVE_WINDOW) \
X(_NET_CLOSE_WINDOW) \
X(_NET_WORKAREA) \
X(_NET_NUMBER_OF_DESKTOPS) \
X(_NET_CURRENT_DESKTOP) \
X(_NET_WM_DESKTOP) \
X(_NET_FRAME_EXTENTS) \
X(_NET_WM_STRUT) \
X(_NET_WM_STRUT_PARTIAL) \
X(_NET_WM_MOVERESIZE) \
X(_NET_WM_STATE) \
X(_NET_WM_STATE_HIDDEN) \
X(_NET_WM_STATE_FULLSCREEN) \
X(_NET_WM_STATE_MAXIMIZED_VERT) \
X(_NET_WM_STATE_MAXIMIZED_HORZ) \
X(_NET_WM_WINDOW_TYPE) \
X(_NET_WM_WINDOW_TYPE_DOCK) \
X(_NET_WM_WINDOW_TYPE_DESKTOP) \
X(_NET_WM_WINDOW_TYPE_SPLASH) \
X(_NET_WM_WINDOW_TYPE_NOTIFICATION) \
X(_NET_WM_WINDOW_TYPE_TOOLTIP) \
X(_NET_WM_WINDOW_TYPE_MENU) \
X(_NET_WM_WINDOW_TYPE_POPUP_MENU) \
X(_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) \
X(_KDE_NET_WM_WINDOW_TYPE_OVERRIDE) \
X(_KDE_NET_WM_WINDOW_TYPE_ON_SCREEN_DISPLAY)

#define X(name) name##_,
enum { ATOM_LIST ATOM_COUNT };
#undef X

typedef struct {
    Window window;
    Window frame;
    int x, y, width, height;
    int mode;
    int minimized;
    int slot;
    int title_height, border, edge;
    int min_width, min_height;
    unsigned *icon;
    int hovered_button;
} Client;

typedef struct {
    int x, y, width, height;
} Rect;

typedef struct {
    Client *client;
    Client origin;
    int edges;
    int start_x, start_y;
} Drag;

static struct {
    unsigned modifier;
    int title_height;
    int border;
    int resize_edge;
    int corner_radius;
    int focus_follows_mouse;
    unsigned long active_color;
    unsigned long inactive_color;
    unsigned long text_color;
    unsigned long dim_color;
    unsigned long border_color;
    unsigned long hover_color;
    unsigned long close_color;
    char font[256];
    char terminal[256];
} settings = {
    .modifier = Mod4Mask,
    .title_height = 30,
    .border = 1,
    .resize_edge = 5,
    .corner_radius = 8,
    .focus_follows_mouse = 1,
    .active_color = 0x2b2d33,
    .inactive_color = 0x212226,
    .text_color = 0xe8e8ea,
    .dim_color = 0x83858d,
    .border_color = 0x43464f,
    .hover_color = 0x41444d,
    .close_color = 0xe0484f,
    .font = DEFAULT_FONT,
    .terminal = "xterm",
};

static Display *display;
static int screen;
static Window root;
static GC gc;
static XftFont *font;
static XContext client_context;
static Atom atoms[ATOM_COUNT];
static Cursor cursors[16];
static Client *active;
static Drag drag;
static Rect work_area;
static int has_panel;

static int ignore_x_error(Display *dpy, XErrorEvent *error)
{
    (void)dpy;
    (void)error;
    return 0;
}

static int screen_width(void)
{
    return DisplayWidth(display, screen);
}

static int screen_height(void)
{
    return DisplayHeight(display, screen);
}

static Client *find_client(Window window)
{
    XPointer data;

    if (XFindContext(display, window, client_context, &data))
        return NULL;
    return (Client *)data;
}

static Window *query_windows(unsigned *count)
{
    Window root_return, parent, *children = NULL;

    if (!XQueryTree(display, root, &root_return, &parent, &children, count)) {
        *count = 0;
        return NULL;
    }
    return children;
}

static void free_windows(Window *windows)
{
    if (windows)
        XFree(windows);
}

static void set_property(Window window, int atom, Atom type, const void *values, int count)
{
    XChangeProperty(display, window, atoms[atom], type, 32, PropModeReplace, values, count);
}

static int get_property(Window window, int atom, long *values, int max_count)
{
    Atom type;
    int format, count = 0;
    unsigned long length, remaining;
    unsigned char *data = NULL;

    int status = XGetWindowProperty(display, window, atoms[atom], 0, max_count, False,
                                    AnyPropertyType, &type, &format, &length, &remaining, &data);
    if (status == Success && format == 32) {
        for (; count < (int)length && count < max_count; count++)
            values[count] = ((long *)data)[count];
    }

    if (data)
        XFree(data);
    return count;
}

static int has_window_type(Window window, int type_atom)
{
    long types[8];
    int count = get_property(window, _NET_WM_WINDOW_TYPE_, types, LENGTH(types));

    for (int i = 0; i < count; i++) {
        if ((Atom)types[i] == atoms[type_atom])
            return 1;
    }
    return 0;
}

static int supports_protocol(Window window, int protocol_atom)
{
    Atom *protocols;
    int count, found = 0;

    if (!XGetWMProtocols(display, window, &protocols, &count))
        return 0;

    for (int i = 0; i < count; i++) {
        if (protocols[i] == atoms[protocol_atom])
            found = 1;
    }
    XFree(protocols);
    return found;
}

static void send_protocol(Window window, int protocol_atom)
{
    XEvent event = {
        .xclient = {
            .type = ClientMessage,
            .window = window,
            .format = 32,
            .message_type = atoms[WM_PROTOCOLS_],
            .data.l = { atoms[protocol_atom], CurrentTime },
        },
    };

    XSendEvent(display, window, False, NoEventMask, &event);
}

static void update_work_area(void)
{
    long reserved_left = 0, reserved_right = 0, reserved_top = 0, reserved_bottom = 0;
    unsigned count;
    Window *windows = query_windows(&count);

    has_panel = 0;

    for (unsigned i = 0; i < count; i++) {
        XWindowAttributes attributes;
        long strut[4];

        if (!XGetWindowAttributes(display, windows[i], &attributes)
            || attributes.map_state != IsViewable
            || !has_window_type(windows[i], _NET_WM_WINDOW_TYPE_DOCK_))
            continue;

        has_panel = 1;

        if (get_property(windows[i], _NET_WM_STRUT_PARTIAL_, strut, 4) < 4
            && get_property(windows[i], _NET_WM_STRUT_, strut, 4) < 4)
            continue;

        if (strut[0] > reserved_left)
            reserved_left = strut[0];
        if (strut[1] > reserved_right)
            reserved_right = strut[1];
        if (strut[2] > reserved_top)
            reserved_top = strut[2];
        if (strut[3] > reserved_bottom)
            reserved_bottom = strut[3];
    }
    free_windows(windows);

    work_area.x = reserved_left;
    work_area.y = reserved_top;
    work_area.width = screen_width() - reserved_left - reserved_right;
    work_area.height = screen_height() - reserved_top - reserved_bottom;

    long values[4] = { work_area.x, work_area.y, work_area.width, work_area.height };
    set_property(root, _NET_WORKAREA_, XA_CARDINAL, values, 4);
}

static void raise_client(Client *client)
{
    XRaiseWindow(display, client->frame);

    if (client->mode == MODE_FULLSCREEN)
        return;

    unsigned count;
    Window *windows = query_windows(&count);

    for (unsigned i = 0; i < count; i++) {
        if (has_window_type(windows[i], _NET_WM_WINDOW_TYPE_DOCK_))
            XRaiseWindow(display, windows[i]);
    }
    free_windows(windows);
}

static void publish_state(Client *client)
{
    long wm_state[2] = { client->minimized ? IconicState : NormalState, None };
    long states[4];
    int count = 0;

    set_property(client->window, WM_STATE_, atoms[WM_STATE_], wm_state, 2);

    if (client->minimized)
        states[count++] = atoms[_NET_WM_STATE_HIDDEN_];
    if (client->mode == MODE_FULLSCREEN)
        states[count++] = atoms[_NET_WM_STATE_FULLSCREEN_];
    if (client->mode == MODE_MAXIMIZED) {
        states[count++] = atoms[_NET_WM_STATE_MAXIMIZED_VERT_];
        states[count++] = atoms[_NET_WM_STATE_MAXIMIZED_HORZ_];
    }

    set_property(client->window, _NET_WM_STATE_, XA_ATOM, states, count);
}

static int frame_width(const Client *client)
{
    if (client->minimized)
        return MINIMIZED_WIDTH;

    switch (client->mode) {
        case MODE_FULLSCREEN:
            return screen_width();
        case MODE_MAXIMIZED:
            return work_area.width - 2 * client->border;
        default:
            return client->width + 2 * client->edge;
    }
}

static void load_icon(Client *client)
{
    Atom type;
    int format;
    unsigned long length = 0, remaining;
    unsigned char *data = NULL;

    free(client->icon);
    client->icon = NULL;

    int status = XGetWindowProperty(display, client->window, atoms[_NET_WM_ICON_], 0, 1 << 20,
                                    False, XA_CARDINAL, &type, &format, &length, &remaining, &data);
    if (status != Success || format != 32) {
        if (data)
            XFree(data);
        return;
    }

    const unsigned long *values = (const unsigned long *)data;
    unsigned long best_offset = 0, best_width = 0, best_height = 0;

    for (unsigned long i = 0; i + 2 < length;) {
        unsigned long width = values[i];
        unsigned long height = values[i + 1];

        if (!width || !height || width > 1024 || height > 1024 || width * height > length - i - 2)
            break;

        int is_better = !best_width
        || (best_width < ICON_SIZE ? width > best_width
        : width >= ICON_SIZE && width < best_width);
        if (is_better) {
            best_offset = i + 2;
            best_width = width;
            best_height = height;
        }
        i += 2 + width * height;
    }

    if (best_width)
        client->icon = malloc(ICON_SIZE * ICON_SIZE * sizeof(*client->icon));

    if (client->icon) {
        for (int y = 0; y < ICON_SIZE; y++) {
            for (int x = 0; x < ICON_SIZE; x++) {
                unsigned long source_x = x * best_width / ICON_SIZE;
                unsigned long source_y = y * best_height / ICON_SIZE;

                client->icon[y * ICON_SIZE + x] =
                values[best_offset + source_y * best_width + source_x];
            }
        }
    }
    XFree(data);
}

static int is_highlighted(const Client *client)
{
    return !client->minimized && client == active;
}

static unsigned long blend(unsigned pixel, unsigned long background)
{
    unsigned long alpha = pixel >> 24;
    unsigned long result = 0;

    for (int shift = 0; shift < 24; shift += 8) {
        unsigned long foreground_channel = pixel >> shift & 255;
        unsigned long background_channel = background >> shift & 255;
        unsigned long mixed =
        (foreground_channel * alpha + background_channel * (255 - alpha)) / 255;

        result |= mixed << shift;
    }
    return result;
}

static void draw_placeholder_icon(Client *client, int top)
{
    XDrawRectangle(display, client->frame, gc, 10, top + 2, 13, 11);
    XDrawLine(display, client->frame, gc, 10, top + 5, 23, top + 5);
}

static void draw_icon(Client *client)
{
    int top = (settings.title_height - ICON_SIZE) / 2;

    XSetForeground(display, gc,
                   is_highlighted(client) ? settings.text_color : settings.dim_color);

    if (!client->icon) {
        draw_placeholder_icon(client, top);
        return;
    }

    char *buffer = malloc(ICON_SIZE * ICON_SIZE * 4);
    if (!buffer)
        return;

    XImage *image = XCreateImage(display, DefaultVisual(display, screen),
                                 DefaultDepth(display, screen), ZPixmap, 0, buffer,
                                 ICON_SIZE, ICON_SIZE, 32, 0);
    if (!image) {
        free(buffer);
        return;
    }

    unsigned long background =
    is_highlighted(client) ? settings.active_color : settings.inactive_color;

    for (int i = 0; i < ICON_SIZE * ICON_SIZE; i++)
        XPutPixel(image, i % ICON_SIZE, i / ICON_SIZE, blend(client->icon[i], background));

    XPutImage(display, client->frame, gc, image, 0, 0, 10, top, ICON_SIZE, ICON_SIZE);
    XDestroyImage(image);
}

static void draw_title(Client *client, int width, unsigned long color)
{
    Atom type;
    int format, is_utf8 = 1;
    unsigned long length = 0, remaining;
    unsigned char *utf8_name = NULL;
    char *legacy_name = NULL;

    int status = XGetWindowProperty(display, client->window, atoms[_NET_WM_NAME_], 0, 256, False,
                                    atoms[UTF8_STRING_], &type, &format, &length, &remaining,
                                    &utf8_name);
    if (status != Success || format != 8 || !length) {
        if (!XFetchName(display, client->window, &legacy_name) || !legacy_name) {
            if (utf8_name)
                XFree(utf8_name);
            return;
        }
        is_utf8 = 0;
        length = strlen(legacy_name);
    }

    const FcChar8 *name = is_utf8 ? utf8_name : (const FcChar8 *)legacy_name;

    XGlyphInfo extents;
    if (is_utf8)
        XftTextExtentsUtf8(display, font, name, length, &extents);
    else
        XftTextExtents8(display, font, name, length, &extents);

    int left_limit = ICON_SIZE + 18;
    int right_limit = width - (client->minimized ? 8 : 3 * settings.title_height + 8);
    int x = (width - extents.xOff) / 2;

    if (x + extents.xOff > right_limit)
        x = right_limit - extents.xOff;
    if (x < left_limit)
        x = left_limit;

    int baseline = (settings.title_height + font->ascent - font->descent) / 2;

    XColor rgb = { .pixel = color };
    XQueryColor(display, DefaultColormap(display, screen), &rgb);
    XftColor xft_color = {
        .pixel = color,
        .color = { rgb.red, rgb.green, rgb.blue, 0xffff },
    };

    XftDraw *canvas = XftDrawCreate(display, client->frame, DefaultVisual(display, screen),
                                    DefaultColormap(display, screen));
    XRectangle clip = { 0, 0, right_limit > 0 ? right_limit : 0, settings.title_height };
    XftDrawSetClipRectangles(canvas, 0, 0, &clip, 1);

    if (is_utf8)
        XftDrawStringUtf8(canvas, &xft_color, font, x, baseline, name, length);
    else
        XftDrawString8(canvas, &xft_color, font, x, baseline, name, length);

    XftDrawDestroy(canvas);
    if (utf8_name)
        XFree(utf8_name);
    if (legacy_name)
        XFree(legacy_name);
}

static void draw_button(Client *client, int button, int width, unsigned long color)
{
    int size = settings.title_height;
    int center_x = width - (BUTTON_CLOSE + 1 - button) * size + size / 2;
    int center_y = size / 2;
    int hovered = client->hovered_button == button;
    Window frame = client->frame;

    if (hovered) {
        int diameter = size - 8;

        XSetForeground(display, gc,
                       button == BUTTON_CLOSE ? settings.close_color : settings.hover_color);
        XFillArc(display, frame, gc, center_x - diameter / 2, center_y - diameter / 2,
                 diameter, diameter, 0, 360 * 64);
    }

    XSetForeground(display, gc, hovered ? settings.text_color : color);

    switch (button) {
        case BUTTON_MINIMIZE:
            XDrawLine(display, frame, gc, center_x - 4, center_y, center_x + 4, center_y);
            break;
        case BUTTON_MAXIMIZE:
            XDrawRectangle(display, frame, gc, center_x - 4, center_y - 4, 8, 8);
            break;
        case BUTTON_CLOSE:
            XDrawLine(display, frame, gc, center_x - 4, center_y - 4, center_x + 4, center_y + 4);
            XDrawLine(display, frame, gc, center_x - 4, center_y + 4, center_x + 4, center_y - 4);
            break;
    }
}

static void draw_frame(Client *client)
{
    int width = frame_width(client);

    XClearWindow(display, client->frame);
    if (!client->title_height)
        return;

    unsigned long color = is_highlighted(client) ? settings.text_color : settings.dim_color;

    draw_icon(client);
    draw_title(client, width, color);

    if (client->minimized)
        return;

    for (int button = BUTTON_MINIMIZE; button <= BUTTON_CLOSE; button++)
        draw_button(client, button, width, color);
}

static int button_at(const Client *client, int x, int y)
{
    int width = frame_width(client);

    if (client->minimized || y < 0 || y >= client->title_height
        || x >= width || x < width - 3 * settings.title_height)
        return BUTTON_NONE;

    return BUTTON_CLOSE - (width - 1 - x) / settings.title_height;
}

static void set_hovered_button(Client *client, int button)
{
    if (client->hovered_button == button)
        return;

    client->hovered_button = button;
    draw_frame(client);
}

static void shape_frame(Client *client, int width, int height, int rounded)
{
    int border = client->border;
    int radius = settings.corner_radius;

    if (radius > settings.title_height / 2)
        radius = settings.title_height / 2;

    if (!rounded || !client->title_height || radius <= 0) {
        XShapeCombineMask(display, client->frame, ShapeBounding, 0, 0, None, ShapeSet);
        return;
    }

    int outer_width = width + 2 * border;
    int outer_height = height + 2 * border;
    XRectangle rows[25];

    for (int y = 0; y < radius; y++) {
        int dy = radius - y;
        int inset = 0;

        while (inset < radius
            && (radius - inset) * (radius - inset) + dy * dy > radius * radius + radius)
            inset++;

        rows[y] = (XRectangle){ inset, y, outer_width - 2 * inset, 1 };
    }
    rows[radius] = (XRectangle){ 0, radius, outer_width, outer_height - radius };

    XShapeCombineRectangles(display, client->frame, ShapeBounding, -border, -border,
                            rows, radius + 1, ShapeSet, YXBanded);
}

static void layout_minimized(Client *client)
{
    if (has_panel) {
        XUnmapWindow(display, client->frame);
        return;
    }

    int x = client->slot * (MINIMIZED_WIDTH + 2 * settings.border);
    int y = screen_height() - settings.title_height - 2 * settings.border;

    XMoveResizeWindow(display, client->frame, x, y, MINIMIZED_WIDTH, settings.title_height);
    shape_frame(client, MINIMIZED_WIDTH, settings.title_height, 1);
    XMapWindow(display, client->frame);
    draw_frame(client);
}

static Rect client_geometry(const Client *client)
{
    Rect area = { client->x, client->y, client->width, client->height };

    if (client->mode == MODE_MAXIMIZED) {
        area.x = work_area.x;
        area.y = work_area.y;
        area.width = work_area.width - 2 * client->border;
        area.height = work_area.height - client->title_height - 2 * client->border;
    } else if (client->mode == MODE_FULLSCREEN) {
        area.x = -client->border;
        area.y = -client->border - client->title_height;
        area.width = screen_width();
        area.height = screen_height();
    }
    return area;
}

static void apply_layout(Client *client)
{
    if (client->minimized) {
        layout_minimized(client);
        return;
    }

    Rect area = client_geometry(client);
    int title = client->title_height;
    int border = client->border;
    int edge = client->mode == MODE_NORMAL ? client->edge : 0;
    int outer_width = area.width + 2 * edge;
    int outer_height = area.height + title + edge;

    XMoveResizeWindow(display, client->frame, area.x, area.y, outer_width, outer_height);
    XMoveResizeWindow(display, client->window, edge, title, area.width, area.height);
    shape_frame(client, outer_width, outer_height, client->mode == MODE_NORMAL);
    XMapWindow(display, client->frame);

    long extents[4] = { border + edge, border + edge, title + border, border + edge };
    set_property(client->window, _NET_FRAME_EXTENTS_, XA_CARDINAL, extents, 4);

    XEvent event = {
        .xconfigure = {
            .type = ConfigureNotify,
            .event = client->window,
            .window = client->window,
            .x = area.x + border + edge,
            .y = area.y + border + title,
            .width = area.width,
            .height = area.height,
        },
    };
    XSendEvent(display, client->window, False, StructureNotifyMask, &event);

    draw_frame(client);
}

static void paint_frame(Client *client, unsigned long background)
{
    XSetWindowBackground(display, client->frame, background);
    XSetWindowBorder(display, client->frame, settings.border_color);
    draw_frame(client);
}

static void highlight(Client *client)
{
    Client *previous = active;

    active = client;
    if (previous && previous != client)
        paint_frame(previous, settings.inactive_color);
    paint_frame(client, settings.active_color);

    set_property(root, _NET_ACTIVE_WINDOW_, XA_WINDOW, &client->window, 1);
}

static void clear_active(void)
{
    active = NULL;
    XDeleteProperty(display, root, atoms[_NET_ACTIVE_WINDOW_]);
}

static void focus_client(Client *client)
{
    if (!client || client->minimized)
        return;

    XSetInputFocus(display, client->window, RevertToPointerRoot, CurrentTime);
    if (supports_protocol(client->window, WM_TAKE_FOCUS_))
        send_protocol(client->window, WM_TAKE_FOCUS_);
    highlight(client);
}

static void restore_client(Client *client)
{
    client->minimized = 0;
    publish_state(client);
    apply_layout(client);
    raise_client(client);
    focus_client(client);
}

static int first_free_slot(void)
{
    unsigned count;
    Window *windows = query_windows(&count);
    int slot = 0, taken = 1;

    while (taken) {
        taken = 0;
        for (unsigned i = 0; i < count; i++) {
            Client *other = find_client(windows[i]);

            if (other && other->minimized && other->slot == slot) {
                slot++;
                taken = 1;
                break;
            }
        }
    }
    free_windows(windows);
    return slot;
}

static void minimize_client(Client *client)
{
    int slot = first_free_slot();

    client->minimized = 1;
    client->hovered_button = BUTTON_NONE;
    client->slot = slot;
    publish_state(client);
    apply_layout(client);
    paint_frame(client, settings.inactive_color);

    if (active == client) {
        XSetInputFocus(display, PointerRoot, RevertToPointerRoot, CurrentTime);
        clear_active();
    }
}

static void toggle_mode(Client *client, int mode)
{
    client->mode = client->mode == mode ? MODE_NORMAL : mode;
    client->hovered_button = BUTTON_NONE;
    publish_state(client);
    apply_layout(client);
    raise_client(client);
    focus_client(client);
}

static void close_client(Client *client)
{
    if (supports_protocol(client->window, WM_DELETE_WINDOW_))
        send_protocol(client->window, WM_DELETE_WINDOW_);
    else
        XKillClient(display, client->window);
}

static void restore_next(void)
{
    unsigned count;
    Window *windows = query_windows(&count);

    for (unsigned i = 0; i < count; i++) {
        Client *client = find_client(windows[i]);

        if (client) {
            restore_client(client);
            break;
        }
    }
    free_windows(windows);
}

static void begin_drag(Client *client, int edges, int x, int y)
{
    if (client->mode != MODE_NORMAL)
        return;

    drag.client = client;
    drag.origin = *client;
    drag.edges = edges;
    drag.start_x = x;
    drag.start_y = y;
}

static void update_drag(int x, int y)
{
    Client *client = drag.client;
    const Client *origin = &drag.origin;
    int dx = x - drag.start_x;
    int dy = y - drag.start_y;

    if (!drag.edges) {
        client->x = origin->x + dx;
        client->y = origin->y + dy;
    }

    if (drag.edges & (EDGE_LEFT | EDGE_RIGHT)) {
        int width = origin->width + (drag.edges & EDGE_LEFT ? -dx : dx);

        client->width = width > client->min_width ? width : client->min_width;
        if (drag.edges & EDGE_LEFT)
            client->x = origin->x + origin->width - client->width;
    }

    if (drag.edges & (EDGE_TOP | EDGE_BOTTOM)) {
        int height = origin->height + (drag.edges & EDGE_TOP ? -dy : dy);

        client->height = height > client->min_height ? height : client->min_height;
        if (drag.edges & EDGE_TOP)
            client->y = origin->y + origin->height - client->height;
    }

    apply_layout(client);
}

static int edges_at(const Client *client, int x, int y)
{
    if (client->mode != MODE_NORMAL || !client->edge || client->minimized)
        return 0;

    int grip = settings.resize_edge;
    int width = client->width + 2 * grip;
    int height = client->height + settings.title_height + grip;
    int edges = 0;

    if (x < grip)
        edges |= EDGE_LEFT;
    if (x >= width - grip)
        edges |= EDGE_RIGHT;
    if (y < TOP_GRIP)
        edges |= EDGE_TOP;
    if (y >= height - grip)
        edges |= EDGE_BOTTOM;

    if (edges & (EDGE_LEFT | EDGE_RIGHT)) {
        if (y < CORNER_GRIP)
            edges |= EDGE_TOP;
        else if (y >= height - CORNER_GRIP)
            edges |= EDGE_BOTTOM;
    }

    if (edges & (EDGE_TOP | EDGE_BOTTOM)) {
        if (x < CORNER_GRIP)
            edges |= EDGE_LEFT;
        else if (x >= width - CORNER_GRIP)
            edges |= EDGE_RIGHT;
    }

    return edges;
}

static void update_client_list(Window window, int add)
{
    static Window clients[MAX_CLIENTS];
    static int count;
    int kept = 0;

    for (int i = 0; i < count; i++) {
        if (clients[i] != window)
            clients[kept++] = clients[i];
    }
    count = kept;

    if (add && count < MAX_CLIENTS)
        clients[count++] = window;

    set_property(root, _NET_CLIENT_LIST_, XA_WINDOW, clients, count);
}

static int map_if_unmanaged_type(Window window)
{
    static const int unmanaged_types[] = {
        _NET_WM_WINDOW_TYPE_DOCK_,
        _NET_WM_WINDOW_TYPE_DESKTOP_,
        _NET_WM_WINDOW_TYPE_SPLASH_,
        _NET_WM_WINDOW_TYPE_NOTIFICATION_,
        _NET_WM_WINDOW_TYPE_TOOLTIP_,
        _NET_WM_WINDOW_TYPE_MENU_,
        _NET_WM_WINDOW_TYPE_POPUP_MENU_,
        _NET_WM_WINDOW_TYPE_DROPDOWN_MENU_,
        _KDE_NET_WM_WINDOW_TYPE_OVERRIDE_,
        _KDE_NET_WM_WINDOW_TYPE_ON_SCREEN_DISPLAY_,
    };

    for (unsigned i = 0; i < LENGTH(unmanaged_types); i++) {
        if (!has_window_type(window, unmanaged_types[i]))
            continue;

        XSelectInput(display, window, StructureNotifyMask | PropertyChangeMask);
        XMapWindow(display, window);
        if (unmanaged_types[i] == _NET_WM_WINDOW_TYPE_DESKTOP_)
            XLowerWindow(display, window);
        else
            XRaiseWindow(display, window);
        update_work_area();
        return 1;
    }
    return 0;
}

static int draws_own_decorations(Window window)
{
    long hints[5] = { 0 };

    return get_property(window, _MOTIF_WM_HINTS_, hints, 5) >= 3
    && (hints[0] & 2)
    && !hints[2];
}

static void read_size_limits(Client *client)
{
    XSizeHints hints;
    long supplied;

    client->min_width = MIN_CLIENT_WIDTH;
    client->min_height = MIN_CLIENT_HEIGHT;

    if (!XGetWMNormalHints(display, client->window, &hints, &supplied)
        || !(hints.flags & PMinSize))
        return;

    if (hints.min_width > client->min_width)
        client->min_width = hints.min_width;
    if (hints.min_height > client->min_height)
        client->min_height = hints.min_height;
}

static void place_client(Client *client)
{
    static int cascade_count;
    int unpositioned = !client->x && !client->y;

    if (unpositioned && client->title_height) {
        int offset = 30 + 40 * (cascade_count++ % 8);

        client->x = work_area.x + offset;
        client->y = work_area.y + offset;
    } else if (unpositioned && client->width < work_area.width
        && client->height < work_area.height) {
        client->x = work_area.x + (work_area.width - client->width) / 2;
    client->y = work_area.y + (work_area.height - client->height) / 2;
        }

        if (client->title_height && client->y < work_area.y)
            client->y = work_area.y;
}

static void create_frame(Client *client)
{
    client->frame = XCreateSimpleWindow(display, root, client->x, client->y,
                                        client->width + 2 * client->edge,
                                        client->height + client->title_height + client->edge,
                                        client->border, settings.border_color,
                                        settings.inactive_color);

    XSelectInput(display, client->frame,
                 SubstructureRedirectMask | SubstructureNotifyMask | ExposureMask
                 | EnterWindowMask | LeaveWindowMask | ButtonPressMask
                 | ButtonReleaseMask | PointerMotionMask);
    XDefineCursor(display, client->frame, cursors[0]);

    XSaveContext(display, client->frame, client_context, (XPointer)client);
    XSaveContext(display, client->window, client_context, (XPointer)client);
}

static void capture_window(Client *client)
{
    XAddToSaveSet(display, client->window);
    XSetWindowBorderWidth(display, client->window, 0);
    XReparentWindow(display, client->window, client->frame, client->edge, client->title_height);
    XSelectInput(display, client->window, PropertyChangeMask | FocusChangeMask);
    XGrabButton(display, AnyButton, AnyModifier, client->window, False, ButtonPressMask,
                GrabModeSync, GrabModeAsync, None, None);
    XMapWindow(display, client->window);
}

static void manage_window(Window window)
{
    XWindowAttributes attributes;

    if (!XGetWindowAttributes(display, window, &attributes) || attributes.override_redirect)
        return;

    if (map_if_unmanaged_type(window))
        return;

    Client *client = calloc(1, sizeof(*client));
    if (!client)
        return;

    client->window = window;
    client->x = attributes.x;
    client->y = attributes.y;
    client->width = attributes.width;
    client->height = attributes.height;

    if (!draws_own_decorations(window)) {
        client->title_height = settings.title_height;
        client->border = settings.border;
        client->edge = settings.resize_edge;
    }

    read_size_limits(client);
    place_client(client);
    create_frame(client);
    capture_window(client);

    long desktop = 0;
    set_property(window, _NET_WM_DESKTOP_, XA_CARDINAL, &desktop, 1);
    update_client_list(window, 1);
    load_icon(client);

    long state[2] = { 0 };
    int starts_minimized =
    get_property(window, WM_STATE_, state, 2) && state[0] == IconicState;

    publish_state(client);
    apply_layout(client);

    if (starts_minimized) {
        minimize_client(client);
    } else {
        raise_client(client);
        focus_client(client);
    }
}

static void unmanage_client(Client *client)
{
    Window window = client->window;

    XUngrabButton(display, AnyButton, AnyModifier, window);
    XReparentWindow(display, window, root, client->x, client->y);
    XRemoveFromSaveSet(display, window);
    XDeleteProperty(display, window, atoms[WM_STATE_]);
    XDeleteContext(display, window, client_context);
    XDeleteContext(display, client->frame, client_context);
    XDestroyWindow(display, client->frame);

    if (active == client)
        clear_active();

    update_client_list(window, 0);
    free(client->icon);
    free(client);
}

static void handle_move_resize_request(Client *client, const XClientMessageEvent *message)
{
    static const int edges_for_direction[] = {
        EDGE_TOP | EDGE_LEFT,
        EDGE_TOP,
        EDGE_TOP | EDGE_RIGHT,
        EDGE_RIGHT,
        EDGE_BOTTOM | EDGE_RIGHT,
        EDGE_BOTTOM,
        EDGE_BOTTOM | EDGE_LEFT,
        EDGE_LEFT,
        0,
    };
    const long cancel = 11;
    long direction = message->data.l[2];
    Window root_return, child;
    int root_x, root_y, window_x, window_y;
    unsigned mask;

    if (direction == cancel) {
        drag.client = NULL;
        XUngrabPointer(display, CurrentTime);
    }

    if (direction < 0 || direction >= (long)LENGTH(edges_for_direction)
        || !XQueryPointer(display, root, &root_return, &child, &root_x, &root_y,
                          &window_x, &window_y, &mask))
        return;

    if (!(mask & (Button1Mask | Button2Mask | Button3Mask)))
        return;

    int edges = edges_for_direction[direction];
    int status = XGrabPointer(display, root, False, ButtonReleaseMask | PointerMotionMask,
                              GrabModeAsync, GrabModeAsync, None, cursors[edges], CurrentTime);
    if (status == GrabSuccess)
        begin_drag(client, edges, message->data.l[0], message->data.l[1]);
}

static int mode_for_state(Atom state)
{
    if (state == atoms[_NET_WM_STATE_FULLSCREEN_])
        return MODE_FULLSCREEN;
    if (state == atoms[_NET_WM_STATE_MAXIMIZED_VERT_]
        || state == atoms[_NET_WM_STATE_MAXIMIZED_HORZ_])
        return MODE_MAXIMIZED;
    return MODE_NORMAL;
}

static void handle_state_request(Client *client, const XClientMessageEvent *message)
{
    long action = message->data.l[0];

    for (int i = 1; i <= 2; i++) {
        Atom state = message->data.l[i];
        int mode = mode_for_state(state);

        if (state == atoms[_NET_WM_STATE_HIDDEN_]) {
            if (client->minimized && action != STATE_ADD)
                restore_client(client);
            else if (!client->minimized && action != STATE_REMOVE)
                minimize_client(client);
        }

        int repeats_maximize = i == 2 && mode == MODE_MAXIMIZED
        && message->data.l[2] != message->data.l[1];
        if (mode == MODE_NORMAL || repeats_maximize)
            continue;

        int enable = action == STATE_TOGGLE ? client->mode != mode : action;
        if (enable != (client->mode == mode))
            toggle_mode(client, mode);
    }
}

static void on_client_message(const XClientMessageEvent *message)
{
    Client *client = find_client(message->window);
    Atom type = message->message_type;

    if (type == atoms[_NET_ACTIVE_WINDOW_]) {
        if (client) {
            restore_client(client);
        } else {
            XRaiseWindow(display, message->window);
            XSetInputFocus(display, message->window, RevertToPointerRoot, CurrentTime);
        }
    }

    if (!client)
        return;

    if (type == atoms[_NET_WM_MOVERESIZE_])
        handle_move_resize_request(client, message);
    else if (type == atoms[_NET_CLOSE_WINDOW_])
        close_client(client);
    else if (type == atoms[WM_CHANGE_STATE_] && message->data.l[0] == IconicState
        && !client->minimized)
        minimize_client(client);
    else if (type == atoms[_NET_WM_STATE_])
        handle_state_request(client, message);
}

static void on_map_request(const XMapRequestEvent *request)
{
    Client *client = find_client(request->window);

    if (client)
        restore_client(client);
    else
        manage_window(request->window);
}

static void on_configure_request(const XConfigureRequestEvent *request)
{
    Client *client = find_client(request->window);

    if (!client || request->window != client->window) {
        XWindowChanges changes = {
            request->x, request->y, request->width, request->height,
            request->border_width, request->above, request->detail,
        };
        XConfigureWindow(display, request->window, request->value_mask, &changes);
        return;
    }

    if (request->value_mask & CWX)
        client->x = request->x;
    if (request->value_mask & CWY)
        client->y = request->y;
    if (request->value_mask & CWWidth)
        client->width = request->width;
    if (request->value_mask & CWHeight)
        client->height = request->height;

    apply_layout(client);

    if (request->value_mask & CWStackMode && request->detail == Above)
        raise_client(client);
}

static void on_window_gone(Window window)
{
    Client *client = find_client(window);

    if (!client) {
        update_work_area();
        return;
    }

    if (client->window != window)
        return;

    if (drag.client == client)
        drag.client = NULL;
    unmanage_client(client);
}

static void on_focus_change(const XFocusChangeEvent *event)
{
    if (event->mode == NotifyGrab || event->mode == NotifyUngrab
        || event->detail == NotifyPointer || event->detail == NotifyInferior)
        return;

    Client *client = find_client(event->window);
    if (!client)
        return;

    if (event->type == FocusIn && !client->minimized) {
        highlight(client);
    } else if (event->type == FocusOut && active == client) {
        clear_active();
        paint_frame(client, settings.inactive_color);
    }
}

static void on_property_change(const XPropertyEvent *event)
{
    Client *client = find_client(event->window);

    if (client && (event->atom == XA_WM_NAME || event->atom == atoms[_NET_WM_NAME_]))
        draw_frame(client);

    if (client && event->atom == atoms[_NET_WM_ICON_]) {
        load_icon(client);
        draw_frame(client);
    }

    if (event->atom == atoms[_NET_WM_STRUT_PARTIAL_])
        update_work_area();
}

static void on_button_press(const XButtonEvent *press)
{
    Window target = press->window == root ? press->subwindow : press->window;
    Client *client = target ? find_client(target) : NULL;

    if (!client)
        return;

    if (press->window == client->window) {
        raise_client(client);
        focus_client(client);
        XAllowEvents(display, ReplayPointer, press->time);
        return;
    }

    if (press->window == client->frame && press->subwindow)
        return;

    if (client->minimized) {
        restore_client(client);
        return;
    }

    raise_client(client);
    focus_client(client);

    if (press->window == client->frame && press->button == Button1) {
        int edges = edges_at(client, press->x, press->y);

        if (edges) {
            begin_drag(client, edges, press->x_root, press->y_root);
            return;
        }

        switch (button_at(client, press->x, press->y)) {
            case BUTTON_CLOSE:
                close_client(client);
                return;
            case BUTTON_MAXIMIZE:
                toggle_mode(client, MODE_MAXIMIZED);
                return;
            case BUTTON_MINIMIZE:
                minimize_client(client);
                return;
        }
    }

    int edges = 0;

    if (press->button == Button3) {
        XWindowAttributes frame;

        if (!XGetWindowAttributes(display, client->frame, &frame))
            return;

        edges |= press->x_root < frame.x + frame.width / 2 ? EDGE_LEFT : EDGE_RIGHT;
        edges |= press->y_root < frame.y + frame.height / 2 ? EDGE_TOP : EDGE_BOTTOM;
    }

    begin_drag(client, edges, press->x_root, press->y_root);
}

static void on_motion(XEvent *event)
{
    if (drag.client) {
        while (XCheckTypedEvent(display, MotionNotify, event))
            ;
        update_drag(event->xmotion.x_root, event->xmotion.y_root);
        return;
    }

    const XMotionEvent *motion = &event->xmotion;
    Client *client = find_client(motion->window);

    if (!client || motion->window != client->frame)
        return;

    int edges = motion->subwindow ? 0 : edges_at(client, motion->x, motion->y);
    XDefineCursor(display, client->frame, cursors[edges]);

    int button = motion->subwindow ? BUTTON_NONE : button_at(client, motion->x, motion->y);
    set_hovered_button(client, button);
}

static void on_leave(const XCrossingEvent *event)
{
    Client *client = find_client(event->window);

    if (drag.client || !client || event->window != client->frame)
        return;

    if (event->detail == NotifyInferior)
        XDefineCursor(display, client->frame, cursors[0]);
    set_hovered_button(client, BUTTON_NONE);
}

static void spawn_terminal(void)
{
    if (fork())
        return;

    close(ConnectionNumber(display));
    setsid();
    signal(SIGCHLD, SIG_DFL);
    execl("/bin/sh", "sh", "-c", settings.terminal, (char *)NULL);
    _exit(1);
}

static void restart(char **argv)
{
    unsigned count;
    Window *windows = query_windows(&count);

    for (unsigned i = 0; i < count; i++) {
        Client *client = find_client(windows[i]);

        if (client && client->frame == windows[i]) {
            XResizeWindow(display, client->window, client->width, client->height);
            unmanage_client(client);
        }
    }
    free_windows(windows);

    XSync(display, False);
    XCloseDisplay(display);
    execvp(argv[0], argv);
    exit(1);
}

static void on_key_press(XKeyEvent *event, char **argv)
{
    int shift = event->state & ShiftMask;

    switch (XLookupKeysym(event, 0)) {
        case XK_e:
            if (shift)
                exit(0);
        break;
        case XK_r:
            if (shift)
                restart(argv);
        break;
        case XK_Return:
            spawn_terminal();
            break;
        case XK_Tab:
            restore_next();
            break;
        case XK_q:
            if (active)
                close_client(active);
        break;
        case XK_f:
            if (active)
                toggle_mode(active, MODE_FULLSCREEN);
        break;
        case XK_x:
            if (active)
                toggle_mode(active, MODE_MAXIMIZED);
        break;
        case XK_m:
            if (active)
                minimize_client(active);
        break;
    }
}

static unsigned long parse_color(const char *name, unsigned long fallback)
{
    XColor color;
    Colormap colormap = DefaultColormap(display, screen);

    if (XParseColor(display, colormap, name, &color) && XAllocColor(display, colormap, &color))
        return color.pixel;
    return fallback;
}

static int parse_clamped(const char *value, int min, int max)
{
    int number = atoi(value);

    if (number < min)
        return min;
    return number > max ? max : number;
}

static void apply_setting(const char *key, const char *value)
{
    const struct {
        const char *key;
        unsigned long *target;
    } colors[] = {
        { "active_color", &settings.active_color },
        { "inactive_color", &settings.inactive_color },
        { "text_color", &settings.text_color },
        { "dim_color", &settings.dim_color },
        { "border_color", &settings.border_color },
        { "hover_color", &settings.hover_color },
        { "close_color", &settings.close_color },
    };
    const struct {
        const char *key;
        int *target;
        int min, max;
    } numbers[] = {
        { "title_height", &settings.title_height, 18, 48 },
        { "border", &settings.border, 0, 10 },
        { "resize_edge", &settings.resize_edge, 1, 20 },
        { "corner_radius", &settings.corner_radius, 0, 24 },
    };

    for (unsigned i = 0; i < LENGTH(colors); i++) {
        if (!strcmp(key, colors[i].key)) {
            *colors[i].target = parse_color(value, *colors[i].target);
            return;
        }
    }

    for (unsigned i = 0; i < LENGTH(numbers); i++) {
        if (!strcmp(key, numbers[i].key)) {
            *numbers[i].target = parse_clamped(value, numbers[i].min, numbers[i].max);
            return;
        }
    }

    if (!strcmp(key, "mod"))
        settings.modifier = strncmp(value, "alt", 3) ? Mod4Mask : Mod1Mask;
    else if (!strcmp(key, "focus"))
        settings.focus_follows_mouse = strncmp(value, "click", 5) != 0;
    else if (!strcmp(key, "font"))
        snprintf(settings.font, sizeof(settings.font), "%s", value);
    else if (!strcmp(key, "terminal"))
        snprintf(settings.terminal, sizeof(settings.terminal), "%s", value);
}

static void load_config(void)
{
    const char *home = getenv("HOME");
    if (!home)
        return;

    char path[512];
    snprintf(path, sizeof(path), "%s/.config/wmdeco.conf", home);

    FILE *file = fopen(path, "r");
    if (!file)
        return;

    char line[320], key[32], value[256];
    while (fgets(line, sizeof(line), file)) {
        if (line[0] != '#' && sscanf(line, "%31s %255[^\n]", key, value) == 2)
            apply_setting(key, value);
    }
    fclose(file);
}

static void create_cursors(void)
{
    static const unsigned shapes[LENGTH(cursors)] = {
        [EDGE_LEFT] = 70,
        [EDGE_RIGHT] = 96,
        [EDGE_TOP] = 138,
        [EDGE_BOTTOM] = 16,
        [EDGE_TOP | EDGE_LEFT] = 134,
        [EDGE_TOP | EDGE_RIGHT] = 136,
        [EDGE_BOTTOM | EDGE_LEFT] = 12,
        [EDGE_BOTTOM | EDGE_RIGHT] = 14,
    };
    const unsigned arrow = 68;

    for (unsigned i = 0; i < LENGTH(cursors); i++)
        cursors[i] = XCreateFontCursor(display, shapes[i] ? shapes[i] : arrow);

    XDefineCursor(display, root, cursors[0]);
}

static int load_font(void)
{
    font = XftFontOpenName(display, screen, settings.font);
    if (!font)
        font = XftFontOpenName(display, screen, DEFAULT_FONT);
    return font != NULL;
}

static void advertise_ewmh(void)
{
    #define X(name) #name,
    char *names[] = { ATOM_LIST };
    #undef X
    XInternAtoms(display, names, ATOM_COUNT, False, atoms);

    Window check = XCreateSimpleWindow(display, root, -1, -1, 1, 1, 0, 0, 0);
    long desktop_count = 1, current_desktop = 0;

    set_property(check, _NET_SUPPORTING_WM_CHECK_, XA_WINDOW, &check, 1);
    set_property(root, _NET_SUPPORTING_WM_CHECK_, XA_WINDOW, &check, 1);
    XChangeProperty(display, check, atoms[_NET_WM_NAME_], atoms[UTF8_STRING_], 8,
                    PropModeReplace, (const unsigned char *)"wmdeco", 6);
    set_property(root, _NET_SUPPORTED_, XA_ATOM, atoms, ATOM_COUNT);
    set_property(root, _NET_NUMBER_OF_DESKTOPS_, XA_CARDINAL, &desktop_count, 1);
    set_property(root, _NET_CURRENT_DESKTOP_, XA_CARDINAL, &current_desktop, 1);
    set_property(root, _NET_CLIENT_LIST_, XA_WINDOW, NULL, 0);
}

static void grab_key(KeySym key, unsigned modifiers)
{
    XGrabKey(display, XKeysymToKeycode(display, key), modifiers, root, True,
             GrabModeAsync, GrabModeAsync);
}

static void grab_bindings(void)
{
    static const KeySym keys[] = { XK_Return, XK_Tab, XK_q, XK_f, XK_m, XK_x };
    static const unsigned lock_masks[] = { 0, LockMask, Mod2Mask, LockMask | Mod2Mask };
    static const unsigned buttons[] = { Button1, Button3 };

    for (unsigned lock = 0; lock < LENGTH(lock_masks); lock++) {
        unsigned modifiers = settings.modifier | lock_masks[lock];

        for (unsigned i = 0; i < LENGTH(keys); i++)
            grab_key(keys[i], modifiers);

        grab_key(XK_e, modifiers | ShiftMask);
        grab_key(XK_r, modifiers | ShiftMask);

        for (unsigned i = 0; i < LENGTH(buttons); i++)
            XGrabButton(display, buttons[i], modifiers, root, False,
                        ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                        GrabModeAsync, GrabModeAsync, None, None);
    }
}

static void adopt_existing_windows(void)
{
    unsigned count;
    Window *windows = query_windows(&count);

    for (unsigned i = 0; i < count; i++) {
        XWindowAttributes attributes;
        long state[2];

        if (!XGetWindowAttributes(display, windows[i], &attributes)
            || attributes.override_redirect)
            continue;

        int iconic = attributes.map_state != IsViewable
        && get_property(windows[i], WM_STATE_, state, 2)
        && state[0] == IconicState;

        if (attributes.map_state == IsViewable || iconic)
            manage_window(windows[i]);
    }
    free_windows(windows);
}

static void handle_event(XEvent *event, char **argv)
{
    switch (event->type) {
        case MapRequest:
            on_map_request(&event->xmaprequest);
            break;
        case ConfigureRequest:
            on_configure_request(&event->xconfigurerequest);
            break;
        case UnmapNotify:
            on_window_gone(event->xunmap.window);
            break;
        case DestroyNotify:
            on_window_gone(event->xdestroywindow.window);
            break;
        case ClientMessage:
            on_client_message(&event->xclient);
            break;
        case FocusIn:
        case FocusOut:
            on_focus_change(&event->xfocus);
            break;
        case Expose:
            if (!event->xexpose.count) {
                Client *client = find_client(event->xexpose.window);

                if (client)
                    draw_frame(client);
            }
            break;
        case PropertyNotify:
            on_property_change(&event->xproperty);
            break;
        case EnterNotify:
            if (settings.focus_follows_mouse && event->xcrossing.mode == NotifyNormal)
                focus_client(find_client(event->xcrossing.window));
        break;
        case LeaveNotify:
            on_leave(&event->xcrossing);
            break;
        case KeyPress:
            on_key_press(&event->xkey, argv);
            break;
        case ButtonPress:
            on_button_press(&event->xbutton);
            break;
        case MotionNotify:
            on_motion(event);
            break;
        case ButtonRelease:
            drag.client = NULL;
            XUngrabPointer(display, CurrentTime);
            break;
    }
}

int main(int argc, char **argv)
{
    (void)argc;

    display = XOpenDisplay(NULL);
    if (!display)
        return 1;

    screen = DefaultScreen(display);
    root = DefaultRootWindow(display);

    signal(SIGCHLD, SIG_IGN);
    XSelectInput(display, root, SubstructureRedirectMask);
    XSync(display, False);
    XSetErrorHandler(ignore_x_error);

    create_cursors();
    client_context = XUniqueContext();
    gc = XCreateGC(display, root, 0, NULL);
    load_config();

    if (!load_font()) {
        fprintf(stderr, "wmdeco: no usable font\n");
        return 1;
    }

    advertise_ewmh();
    update_work_area();
    grab_bindings();
    adopt_existing_windows();

    XEvent event;
    while (!XNextEvent(display, &event))
        handle_event(&event, argv);

    return 0;
}
