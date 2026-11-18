#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <math.h>
#include <pthread.h>

#include "raylib.h"
#include "config.h"
#include "dynamic_fucking_arrays.h"

typedef struct { 
    int x, y; 
} Selection;

typedef struct {
    char path[512];
    Texture2D texture;
    int thumb_w;
    int thumb_h;
    bool loaded;
    bool queued;
} Thumbnail;

typedef enum { THUMBNAIL, IMAGE, DIRECTORY } Mode;

static Mode mode = THUMBNAIL;

static int window_width  = 800;
static int window_height = 600;
static int scroll_offset = 0;

static float zoom   = 1.0f;
static float move_x = 0.0f;
static float move_y = 0.0f;

static int cols = 0;

static Selection selection = {0, 0};
static Array entries = {0};
static Array files = {0};

static Texture2D selected_texture;
static bool selected_texture_loaded = false;
static size_t selected_texture_index = (size_t)-1;

static Font font;

#define WORK_CAP  8192
#define READY_CAP 8192
#define MAX_THREADS 8

typedef struct { 
    Image image; 
    int index; 
} ReadyItem;

typedef struct { 
    int index; 
    int dist; 
} LoadJob;

typedef struct {
    int items[WORK_CAP];
    int head, tail, count;
} WorkQ;

typedef struct {
    ReadyItem items[READY_CAP];
    int head, tail, count;
} ReadyQ;

typedef struct {
    WorkQ work;
    ReadyQ ready;
    pthread_mutex_t work_lock;
    pthread_mutex_t ready_lock;
    pthread_t threads[MAX_THREADS];
    int num_threads;
    volatile bool running;
} Loader;

static Loader loader;

static void wq_push(WorkQ *q, int v) {
    if (q->count >= WORK_CAP) return;
    q->items[q->tail] = v;
    q->tail = (q->tail + 1) & (WORK_CAP - 1);
    q->count++;
}

static int wq_pop(WorkQ *q) {
    if (q->count == 0) return -1;
    int v = q->items[q->head];
    q->head = (q->head + 1) & (WORK_CAP - 1);
    q->count--;
    return v;
}

static void rq_push(ReadyQ *q, ReadyItem item) {
    if (q->count >= READY_CAP) return;
    q->items[q->tail] = item;
    q->tail = (q->tail + 1) & (READY_CAP - 1);
    q->count++;
}

static ReadyItem rq_pop(ReadyQ *q) {
    if (q->count == 0) return (ReadyItem){.index = -1};
    ReadyItem v = q->items[q->head];
    q->head = (q->head + 1) & (READY_CAP - 1);
    q->count--;
    return v;
}

static void *loader_thread(void *arg) {
    Loader *L = arg;
    while (L->running) {
        int idx = -1;
        pthread_mutex_lock(&L->work_lock);
        idx = wq_pop(&L->work);
        pthread_mutex_unlock(&L->work_lock);

        if (idx < 0) { usleep(500); continue; }
        if (!L->running) break;
        if (idx >= (int)entries.len) continue;

        Thumbnail *e = DA_GETP(&entries, Thumbnail, idx);
        if (e->loaded) continue;

        Image img = LoadImage(e->path);
        if (!img.data) continue;

        int tw, th;
        if (img.width > img.height) {
            tw = THUMB_SIZE;
            th = (THUMB_SIZE * img.height) / img.width;
        } else {
            th = THUMB_SIZE;
            tw = (THUMB_SIZE * img.width) / img.height;
        }
        ImageResize(&img, tw, th);

        ReadyItem ri = { .image = img, .index = idx };
        pthread_mutex_lock(&L->ready_lock);
        rq_push(&L->ready, ri);
        pthread_mutex_unlock(&L->ready_lock);
    }
    return NULL;
}

static void loader_init(Loader *L) {
    memset(L, 0, sizeof(*L));
    pthread_mutex_init(&L->work_lock, NULL);
    pthread_mutex_init(&L->ready_lock, NULL);

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > MAX_THREADS) ncpu = MAX_THREADS;
    L->num_threads = (int)ncpu;
    L->running = true;

    for (int i = 0; i < L->num_threads; i++)
        pthread_create(&L->threads[i], NULL, loader_thread, L);
}

static void loader_stop(Loader *L) {
    L->running = false;
    for (int i = 0; i < L->num_threads; i++)
        pthread_join(L->threads[i], NULL);

    pthread_mutex_lock(&L->ready_lock);
    while (L->ready.count > 0) {
        ReadyItem ri = rq_pop(&L->ready);
        UnloadImage(ri.image);
    }
    pthread_mutex_unlock(&L->ready_lock);

    pthread_mutex_lock(&L->work_lock);
    while (L->work.count > 0) wq_pop(&L->work);
    pthread_mutex_unlock(&L->work_lock);

    pthread_mutex_destroy(&L->work_lock);
    pthread_mutex_destroy(&L->ready_lock);
}

static void loader_submit(int index) {
    pthread_mutex_lock(&loader.work_lock);
    wq_push(&loader.work, index);
    pthread_mutex_unlock(&loader.work_lock);
}

static void loader_drain(void) {
    pthread_mutex_lock(&loader.ready_lock);
    while (loader.ready.count > 0) {
        ReadyItem ri = rq_pop(&loader.ready);
        if (ri.index >= 0 && ri.index < (int)entries.len) {
            Thumbnail *e = DA_GETP(&entries, Thumbnail, ri.index);
            if (!e->loaded) {
                e->texture = LoadTextureFromImage(ri.image);
                e->thumb_w = ri.image.width;
                e->thumb_h = ri.image.height;
                e->loaded  = true;
            }
            e->queued = false;
        }
        UnloadImage(ri.image);
    }
    pthread_mutex_unlock(&loader.ready_lock);
}

static bool copy_raylib_image_to_clipboard(Image img) {
    int file_size = 0;
    // Encode raw pixels into a PNG byte buffer in memory
    unsigned char *png_data = ExportImageToMemory(img, ".png", &file_size);
    if (!png_data || file_size <= 0) return false;

    FILE *pipe = popen("xclip -selection clipboard -t image/png", "w");
    if (!pipe) {
        MemFree(png_data);
        return false;
    }

    size_t written = fwrite(png_data, 1, (size_t)file_size, pipe);
    int status = pclose(pipe);

    MemFree(png_data);

    return (written == (size_t)file_size) && (status == 0);
}

static bool is_png(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) return false;
    return b[0]==0x89 && b[1]==0x50 && b[2]==0x4E && b[3]==0x47
        && b[4]==0x0D && b[5]==0x0A && b[6]==0x1A && b[7]==0x0A;
}

static bool is_webp(FILE *f) {
    unsigned char b[12];
    if (fread(b, 1, 12, f) != 12) return false;

    bool is_riff = (b[0] == 0x52 && b[1] == 0x49 && b[2] == 0x46 && b[3] == 0x46);

    bool is_webp = (b[8] == 0x57 && b[9] == 0x45 && b[10] == 0x42 && b[11] == 0x50);

    return is_riff && is_webp;
}

static bool is_jpeg(FILE *f) {
    unsigned char b[3];
    if (fread(b, 1, 3, f) != 3) return false;
    return b[0]==0xFF && b[1]==0xD8 && b[2]==0xFF;
}

static bool is_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return S_ISREG(st.st_mode);
}

static bool is_image(FILE *f) {
    bool ok = is_png(f);
    if (!ok) { 
        fseek(f, 0, SEEK_SET); 
        ok = is_jpeg(f); 
    }

    if (!ok) { 
        fseek(f, 0, SEEK_SET); 
        ok = is_webp(f); 
    }
    fclose(f);

    return ok;
}

static bool load_image(const char *full) {
    if (!is_file(full)) return false;

    FILE *f = fopen(full, "rb");
    if (!f) return false;
    bool ok = is_image(f);
    if (!ok) return false;

    Thumbnail e = {0};
    snprintf(e.path, sizeof(e.path), "%s", full);
    DA_APPEND(&entries, e);

    return true;
}

static void scan_images(const char *dir_path) {
    DIR *dr = opendir(dir_path);
    if (!dr) { 
        fprintf(stderr, "opendir failed: %s\n", dir_path); 
        return; 
    }

    struct dirent *de;
    while ((de = readdir(dr)) != NULL) {
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        if (!load_image(full)) {
            continue;
        }
    }
    closedir(dr);
}

typedef enum { VIDEO, AUDIO, TXT, IMG, DIH } FILE_TYPES;

// TODO implement file directory
typedef struct {
    char *filename;
} _File;

static void scan_files(const char *dir_path) {
    DIR *dr = opendir(dir_path);
    if (!dr) { fprintf(stderr, "FUCK YOU NIGGER: %s\n", dir_path); return; }

    struct dirent *de;
    while ((de = readdir(dr)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        _File file = {0};
        snprintf(file.filename, sizeof(file.filename), "%s", full);
        DA_APPEND(&files, file);
    }
    closedir(dr);
}


static int last_row_cols(void) {
    if (entries.len == 0 || cols == 0) return 0;
    int rem = entries.len % cols;
    return rem == 0 ? cols : rem;
}

static int max_row(void) {
    if (entries.len == 0 || cols == 0) return 0;
    return (entries.len - 1) / cols;
}

static void clamp_selection(void) {
    if (entries.len == 0) { selection.x = 0; selection.y = 0; return; }
    int mrow = max_row();
    if (selection.y > mrow) selection.y = mrow;
    if (selection.y < 0)    selection.y = 0;
    int rc = (selection.y == mrow) ? last_row_cols() : cols;
    if (selection.x > rc - 1) selection.x = rc - 1;
    if (selection.x < 0)      selection.x = 0;
}

static size_t selection_index(void) {
    return (size_t)selection.y * cols + selection.x;
}

/* ── Priority submit ───────────────────────────────────────────────── */

static int cmp_job(const void *a, const void *b) {
    return ((const LoadJob *)a)->dist - ((const LoadJob *)b)->dist;
}

static void submit_visible(void) {
    cols = window_width / (THUMB_SIZE + PAD);
    if (cols < 1) cols = 1;

    int scroll_row   = scroll_offset / (THUMB_SIZE + PAD);
    int rows_visible = window_height / (THUMB_SIZE + PAD) + 3;
    int first = scroll_row * cols;
    int last  = first + rows_visible * cols;
    if (last > (int)entries.len) last = entries.len;

    LoadJob jobs[2048];
    int njobs = 0;

    for (int i = first; i < last && njobs < 2048; i++) {
        Thumbnail *e = DA_GETP(&entries, Thumbnail, i);
        if (!e->loaded && !e->queued) {
            int col = i % cols;
            int row = i / cols;
            int dx = col - selection.x;
            int dy = row - selection.y;
            jobs[njobs].index = i;
            jobs[njobs].dist  = dx * dx + dy * dy;
            njobs++;
        }
    }

    if (njobs > 1) qsort(jobs, njobs, sizeof(LoadJob), cmp_job);

    for (int i = 0; i < njobs; i++) {
        Thumbnail *e = DA_GETP(&entries, Thumbnail, jobs[i].index);
        if (!e->loaded && !e->queued) {
            e->queued = true;
            loader_submit(jobs[i].index);
        }
    }
}

/* ── Scroll ────────────────────────────────────────────────────────── */

static void scroll_to_selection(void) {
    int sel_y_px = selection.y * (THUMB_SIZE + PAD);
    int view_h   = window_height - STATUSBAR_HEIGHT;

    if (sel_y_px < scroll_offset) {
        scroll_offset = sel_y_px;
    } else if (sel_y_px + THUMB_SIZE > scroll_offset + view_h) {
        scroll_offset = sel_y_px + THUMB_SIZE - view_h;
        if (scroll_offset < 0) scroll_offset = 0;
    }
}

/* ── Drawing ───────────────────────────────────────────────────────── */

static void draw_thumbnails(void) {
    int total_grid_w = cols * THUMB_SIZE + (cols - 1) * PAD;
    int start_x = (window_width - total_grid_w) / 2;

    for (size_t i = 0; i < entries.len; i++) {
        Thumbnail *e = DA_GETP(&entries, Thumbnail, i);
        if (!e->loaded) continue;

        int col = i % cols;
        int row = i / cols;

        int cell_x = start_x + col * (THUMB_SIZE + PAD);
        int cell_y = row * (THUMB_SIZE + PAD) - scroll_offset;

        if (cell_y + THUMB_SIZE < 0 || cell_y > window_height) continue;

        int img_x = cell_x + (THUMB_SIZE - e->thumb_w) / 2;
        int img_y = cell_y + (THUMB_SIZE - e->thumb_h) / 2;

        DrawTexture(e->texture, img_x, img_y, WHITE);

        if (selection.x == col && selection.y == row) {
            Rectangle sel_rect = { img_x - 2, img_y - 2,
                                   e->thumb_w + 4, e->thumb_h + 4 };
            DrawRectangleLinesEx(sel_rect, SELECTION_LINE_THICKNESS,
                                 SELECTION_COLOR);
        }
    }
}

static void draw_files(void) {
    int start_x = 10;

    for (size_t i = 0; i < files.len; i++) {
        _File *f = DA_GETP(&files, _File, i);

        DrawTextEx(font, f->filename,
                   (Vector2){8, window_height - STATUSBAR_HEIGHT + 4},
                   STATUSBAR_TEXT_SIZE, 1, STATUSBAR_TEXT_COLOR);
    }
}

static void draw_statusbar(void) {
    DrawRectangle(0, window_height - STATUSBAR_HEIGHT,
                  window_width, STATUSBAR_HEIGHT, STATUSBAR_BACKGROUNDC_COLOR);

    if (entries.len == 0) return;
    size_t idx = selection_index();
    if (idx >= entries.len) return;

    Thumbnail *e = DA_GETP(&entries, Thumbnail, idx);
    const char *fname = strrchr(e->path, '/');
    fname = fname ? fname + 1 : e->path;

    char label[600];
    if (mode == THUMBNAIL) {
        snprintf(label, sizeof(label), "%s  (%zu/%zu)",
                 fname, idx + 1, entries.len);
    } else {
        const char *zm = "fit";
        char zoom_buf[32];
        if (zoom >= 10.0f)      snprintf(zoom_buf, sizeof(zoom_buf), "%.0f%%", zoom * 100);
        else if (zoom >= 1.0f)  snprintf(zoom_buf, sizeof(zoom_buf), "%.1f%%", zoom * 100);
        else                    snprintf(zoom_buf, sizeof(zoom_buf), "%.2f%%", zoom * 100);
        if (zoom > 1.001f || zoom < 0.999f) zm = zoom_buf;
        snprintf(label, sizeof(label), "[%s] %s  (%zu/%zu)",
                 zm, fname, idx + 1, entries.len);
    }

    DrawTextEx(font, label,
               (Vector2){8, window_height - STATUSBAR_HEIGHT + 4},
               STATUSBAR_TEXT_SIZE, 1, STATUSBAR_TEXT_COLOR);
}

static void unload_selected_texture(void) {
    if (selected_texture_loaded) {
        UnloadTexture(selected_texture);
        selected_texture_loaded = false;
        selected_texture_index = (size_t)-1;
    }
    move_x = 0.0f;
    move_y = 0.0f;
}

static void load_selected_texture(void) {
    size_t idx = selection_index();
    if (idx >= entries.len) return;
    if (selected_texture_loaded && selected_texture_index == idx) return;

    unload_selected_texture();

    Thumbnail *entry = DA_GETP(&entries, Thumbnail, idx);
    Image img = LoadImage(entry->path);
    if (!img.data) return;

    int max_w = window_width;
    int max_h = window_height - STATUSBAR_HEIGHT;
    if (img.width > max_w || img.height > max_h) {
        float scale = fminf((float)max_w / img.width, (float)max_h / img.height);
        ImageResize(&img, (int)(img.width * scale), (int)(img.height * scale));
    }

    selected_texture = LoadTextureFromImage(img);
    UnloadImage(img);
    selected_texture_loaded = true;
    selected_texture_index = idx;
    zoom = 1.0f;
}

static void draw_selected_image(void) {
    load_selected_texture();
    if (!selected_texture_loaded) return;

    float dw = selected_texture.width  * zoom;
    float dh = selected_texture.height * zoom;

    Rectangle src  = { 0, 0,
                       (float)selected_texture.width,
                       (float)selected_texture.height };
    Rectangle dest = {
        window_width  / 2.0f - dw / 2.0f + move_x,
        (window_height - STATUSBAR_HEIGHT) / 2.0f - dh / 2.0f + move_y,
        dw, dh
    };

    DrawTexturePro(selected_texture, src, dest, (Vector2){0,0}, 0.0f, WHITE);
}

/* ── Main ──────────────────────────────────────────────────────────── */

int main(int argc, char **argv) {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    // SetTraceLogLevel(LOG_NONE);
    InitWindow(window_width, window_height, "EPSTEIN");
    SetTargetFPS(FPS);

    font = LoadFont("/usr/share/fonts/TTF/liberation/LiberationMono-Regular.ttf");
    if (!IsFontValid(font)) {
        fprintf(stderr, "failed to load font\n");
        CloseWindow();
        return 1;
    }

    char *cwd = getcwd(NULL, 0);
    if (!cwd) { 
        CloseWindow(); 
        return 1; 
    }

    bool is_argument_single_file = false;
    char full_path[512];
    if (argc > 1) {
        snprintf(full_path, sizeof(full_path), "%s/%s", cwd, argv[1]);
    } else snprintf(full_path, sizeof(full_path), "%s", cwd);

    free(cwd);

    if (is_file(full_path)) {
        FILE *image = fopen(full_path, "rb");
        if (image) {
            is_argument_single_file = is_image(image);
        }
    }

    if (is_argument_single_file) {
        mode = IMAGE;
        if (!load_image(full_path)) {
            CloseWindow(); 
            return 1; 
        }
    } else {
        scan_images(full_path);
    }

    loader_init(&loader);
    submit_visible();

    while (!WindowShouldClose()) {
        window_width  = GetScreenWidth();
        window_height = GetScreenHeight();

        if (!is_argument_single_file) {
            loader_drain();
        }

        if (IsKeyPressed(KEY_Q)) break;

        if (mode == THUMBNAIL) {
            int prev_scroll = scroll_offset;
            scroll_offset -= (int)(GetMouseWheelMove() * (THUMB_SIZE + PAD));
            if (scroll_offset < 0) scroll_offset = 0;

            /* gg / G */
            static int g_count = 0;
            static float g_time = 0;
            bool sh = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);

            if (IsKeyPressed(KEY_G)) {
                if (sh) {
                    selection.y = max_row();
                    selection.x = last_row_cols() - 1;
                    g_count = 0;
                } else {
                    g_count++;
                    g_time = 0.5f;
                    if (g_count >= 2) {
                        selection.x = 0;
                        selection.y = 0;
                        g_count = 0;
                    }
                }
            } else if (IsKeyPressed(KEY_J) || IsKeyPressed(KEY_K) ||
                       IsKeyPressed(KEY_H) || IsKeyPressed(KEY_L) ||
                       IsKeyPressed(KEY_ENTER)) {
                g_count = 0;
            }
            if (g_time > 0) { g_time -= GetFrameTime(); if (g_time <= 0) g_count = 0; }

            if (IsKeyPressed(KEY_H))      selection.x--;
            else if (IsKeyPressed(KEY_L)) selection.x++;
            else if (IsKeyPressed(KEY_J)) selection.y++;
            else if (IsKeyPressed(KEY_K)) selection.y--;

            clamp_selection();
            scroll_to_selection();

            if (scroll_offset != prev_scroll || IsWindowResized())
                submit_visible();

            if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_SPACE)) {
                mode = IMAGE;
                load_selected_texture();
            }
        } else if (mode == IMAGE) {
            float wheel = GetMouseWheelMove();

            if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                Vector2 d = GetMouseDelta();
                move_x += d.x;
                move_y += d.y;
            }

            if (wheel != 0) {
                zoom *= (wheel > 0) ? ZOOM_STEP : (1.0f / ZOOM_STEP);
                if (zoom < ZOOM_MIN) zoom = ZOOM_MIN;
                if (zoom > ZOOM_MAX) zoom = ZOOM_MAX;
            }
            if (IsKeyPressed(KEY_EQUAL)) zoom *= ZOOM_STEP;
            if (IsKeyPressed(KEY_MINUS)) zoom /= ZOOM_STEP;

            if (zoom <= 1.001f && zoom >= 0.999f) {
                size_t idx = selection_index();
                if ((IsKeyPressed(KEY_L) || IsKeyPressed(KEY_RIGHT)) &&
                    idx + 1 < entries.len) {
                    selection.x++;
                    if (selection.x >= cols) { selection.x = 0; selection.y++; }
                    clamp_selection();
                    load_selected_texture();
                }
                if ((IsKeyPressed(KEY_H) || IsKeyPressed(KEY_LEFT)) &&
                    idx > 0) {
                    selection.x--;
                    if (selection.x < 0) {
                        selection.x = cols - 1;
                        if (selection.y > 0) selection.y--;
                    }
                    clamp_selection();
                    load_selected_texture();
                }
            } else {
                float step = MOVE_STEP / zoom;
                if (IsKeyDown(KEY_H)) move_x += step;
                if (IsKeyDown(KEY_L)) move_x -= step;
                if (IsKeyDown(KEY_J)) move_y += step;
                if (IsKeyDown(KEY_K)) move_y -= step;
            }

            if (IsKeyPressed(KEY_E) || IsKeyPressed(KEY_ZERO) ||
                IsKeyPressed(KEY_F)) {
                zoom = 1.0f;
                move_x = move_y = 0.0f;
            }

            if (IsKeyPressed(KEY_R)) {
                unload_selected_texture();
                load_selected_texture();
            }

            if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_ESCAPE)) {
                if (!is_argument_single_file) {
                    unload_selected_texture();
                    mode = THUMBNAIL;
                    submit_visible();
                }
            }

            if (IsKeyPressed(KEY_C)) {
                Thumbnail *entry = DA_GETP(&entries, Thumbnail, selected_texture_index);
                const char *mime = "image/png";
                if (IsFileExtension(entry->path, ".jpg") || IsFileExtension(entry->path, ".jpeg")) {
                    mime = "image/jpeg";
                } else if (IsFileExtension(entry->path, ".webp")) {
                    mime = "image/webp";
                }
                char cmd[1024];
                snprintf(cmd, sizeof(cmd), "xclip -selection clipboard -t %s -i \"%s\"", mime, entry->path);
                system(cmd);
            }

        } else if (mode == DIRECTORY) {
            scan_files(full_path);
        }

        if (IsKeyPressed(KEY_DOWN)){
            mode = DIRECTORY;
        }

        BeginDrawing();
            ClearBackground(BACKGROUND_COLOR);
            switch (mode) {
                case THUMBNAIL: {
                    draw_thumbnails();
                }; break;
                case IMAGE: {
                    draw_selected_image();
                }; break;
                case DIRECTORY: {
                    draw_files();
                }; break;

            }
            if (mode == THUMBNAIL) draw_thumbnails();
            else draw_selected_image();
            draw_statusbar();
        EndDrawing();
    }

    loader_stop(&loader);
    unload_selected_texture();

    for (size_t i = 0; i < entries.len; i++) {
        Thumbnail *e = DA_GETP(&entries, Thumbnail, i);
        if (e->loaded) UnloadTexture(e->texture);
    }
    DA_FREE(&entries);

    UnloadFont(font);
    CloseWindow();
    return 0;
}
