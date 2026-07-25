#include "raylib.h"
#include <stdbool.h>

const bool CACHE_THUMBNAILS = false;

const Color BACKGROUND_COLOR = {
    30, 30, 30, 255
};
const Color SELECTION_COLOR = GREEN;

const float SELECTION_LINE_THICKNESS = 3.5f;

const int FPS              = 30;
const int THUMB_SIZE       = 150;
const int PAD              = 50;

const float MOVE_STEP = 50.0f;
const float ZOOM_STEP = 1.1f;
const float ZOOM_MIN  = 0.1f;
const float ZOOM_MAX  = 10.0f;

const Color STATUSBAR_BACKGROUNDC_COLOR = BLACK;
const Color STATUSBAR_TEXT_COLOR = GREEN;
const int   STATUSBAR_HEIGHT = 20;
const int   STATUSBAR_TEXT_SIZE = 14;
