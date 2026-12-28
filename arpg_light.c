/* -*- mode: c; tab-width: 4; c-basic-offset: 4; c-file-style: "linux" -*- */
//
// This file is part of SDLPAL, and distributed under the same license (GPL v3).
//
// arpg_light.c: Real-time lights and shadows for the scene. L turns them on and off.
//
// The game stays 8-bit. The scene is kept as it was before the health bars, menus and
// dialogs went on top, so whatever differs from it when the screen is shown is left alone.
// Spells give off light in their own colors, a swing flashes, and the leader carries a
// lantern. A line is traced along the ground from each pixel to each light: a character
// standing on it casts a shadow. Walls do not block light, as the map does not say how
// tall they are. The scene is recorded with the lights off too, so that they can come on at once, even
// behind a dialog. PAL_ARPG_LIGHT=0/1 overrides the setting the game starts with.
//

#include "main.h"
#include "arpg.h"
#include <math.h>

#define W 320
#define H 200
#define MAX_ACTORS 64
#define MAX_LIGHTS 12
#define GW 80
#define GH 50

typedef struct tagACTOR { LPCBITMAPRLE lp; int x, y, w, h; float fx, fy, r; } ACTOR;
typedef struct tagLIGHT { float x, y, radius, r, g, b; LPCBITMAPRLE lp; int top; } LIGHT;

static BYTE         g_rgScene[W * H], g_rgGlow[W * H];   // indices; glow: 1 = given off by a spell
static BYTE         g_rgOwner[W * H];                    // 1 + actor
static ACTOR        g_rgActor[MAX_ACTORS];
static LIGHT        g_rgLight[MAX_LIGHTS];
static int          g_nActor, g_nLight;
static BOOL         g_fScene;
static SDL_Surface *g_lpLit;

BOOL
ARPG_LightEnabled(
   VOID
)
{
   static BOOL fRead = FALSE;
   if (!fRead)
   {
      const char *p = getenv("PAL_ARPG_LIGHT");
      fRead = TRUE;
      if (p != NULL && (*p == '0' || *p == '1'))
      {
         gConfig.fArpgLight = (*p == '1');
      }
   }
   return gConfig.fArpgLight && ARPG_Enabled();
}

VOID
ARPG_LightToggle(
   VOID
)
{
   if (ARPG_Enabled())
   {
      gConfig.fArpgLight = !ARPG_LightEnabled();
      PAL_SaveConfig();
      if (gpScreen != NULL)
      {
         VIDEO_UpdateScreen(NULL);
      }
   }
}

//
// Calls lpfn for every opaque pixel of a bitmap that is on the screen.
//
static VOID
EachPixel(
   LPCBITMAPRLE lp,
   int          x,
   int          y,
   VOID       (*lpfn)(int, BYTE, void *),
   void        *lpArg
)
{
   int w, h, i = 0, k, n;

   if (lp[0] == 2 && lp[1] == 0 && lp[2] == 0 && lp[3] == 0)
   {
      lp += 4;
   }
   w = lp[0] | (lp[1] << 8);
   h = lp[2] | (lp[3] << 8);
   lp += 4;
   while (w > 0 && i < w * h)
   {
      BYTE t = *lp++;
      if ((t & 0x80) && t <= 0x80 + w)
      {
         i += t - 0x80;
         continue;
      }
      for (k = 0, n = t; k < n && i < w * h; k++, i++)
      {
         int sx = x + i % w, sy = y + i / w;
         if (sx >= 0 && sx < W && sy >= 0 && sy < H)
         {
            lpfn(sy * W + sx, lp[k], lpArg);
         }
      }
      lp += n;
   }
}

VOID
ARPG_LightBegin(
   VOID
)
{
   g_nActor = g_nLight = 0;
   g_fScene = FALSE;
}

VOID
ARPG_LightActor(
   LPCBITMAPRLE lp,
   int          x,
   int          y,
   int          iLayer
)
{
   ACTOR *a;

   if (!ARPG_Enabled() || g_nActor == MAX_ACTORS)
   {
      return;
   }
   a = &g_rgActor[g_nActor++];
   a->lp = lp;
   a->w = PAL_RLEGetWidth(lp);
   a->h = PAL_RLEGetHeight(lp);
   a->x = x;
   a->y = y - iLayer - a->h;
   a->fx = x + a->w / 2.0f;
   a->fy = y - iLayer - 4.0f;
   a->r = a->w * 0.30f;
   a->r = a->r < 6 ? 6 : a->r > 24 ? 24 : a->r;
}

VOID
ARPG_LightAdd(
   int x, int y, int iRadius,
   float r, float g, float b
)
{
   if (ARPG_Enabled() && g_nLight < MAX_LIGHTS)
   {
      LIGHT l = { (float)x, (float)y, (float)iRadius, r, g, b, NULL, 0 };
      g_rgLight[g_nLight++] = l;
   }
}

static VOID MarkGlow(int i, BYTE c, void *p) { (void)c; (void)p; g_rgGlow[i] = 1; }
static VOID MarkOwner(int i, BYTE c, void *p) { (void)c; g_rgOwner[i] = *(BYTE *)p; }

//
// A frame of a spell, drawn at x, y (top left), standing on the ground at ybase
//
VOID
ARPG_LightSpell(
   LPCBITMAPRLE lp, int x, int y, int ybase
)
{
   if (ARPG_Enabled() && g_nLight < MAX_LIGHTS)
   {
      LIGHT l = { (float)x, (float)ybase, 150, 0, 0, 0, lp, y };
      g_rgLight[g_nLight++] = l;
   }
}

static int
ByFoot(
   const void *a, const void *b
)
{
   float d = ((const ACTOR *)a)->fy - ((const ACTOR *)b)->fy;
   return (d > 0) - (d < 0);
}

typedef struct { const SDL_Color *pal; float r, g, b, x, n; } SUM;

static VOID
AddUp(
   int i, BYTE c, void *p
)
{
   SUM  *s = p;
   float l = (s->pal[c].r + s->pal[c].g + s->pal[c].b) / 765.0f;
   l *= l;
   s->r += s->pal[c].r * l; s->g += s->pal[c].g * l; s->b += s->pal[c].b * l;
   s->x += (i % W) * l; s->n += l;
}

static const SDL_Color *
Palette(
   SDL_Surface *lpSurface
)
{
#if SDL_VERSION_ATLEAST(3,0,0)
   return SDL_GetSurfacePalette(lpSurface)->colors;
#else
   return lpSurface->format->palette->colors;
#endif
}

//
// The scene is complete and nothing else has been drawn over it
//
VOID
ARPG_LightCapture(
   VOID
)
{
   int i;

   if (!ARPG_Enabled() || gpScreen->pixels == NULL)
   {
      return;
   }
   for (i = 0; i < H; i++)
   {
      memcpy(g_rgScene + i * W, (BYTE *)gpScreen->pixels + i * gpScreen->pitch, W);
   }
   memset(g_rgGlow, 0, sizeof(g_rgGlow));
   memset(g_rgOwner, 0, sizeof(g_rgOwner));
   qsort(g_rgActor, g_nActor, sizeof(ACTOR), ByFoot);
   for (i = 0; i < g_nActor; i++)
   {
      BYTE n = (BYTE)(i + 1);
      EachPixel(g_rgActor[i].lp, g_rgActor[i].x, g_rgActor[i].y, MarkOwner, &n);
   }
   for (i = 0; i < g_nLight; i++)
   {
      LIGHT *l = &g_rgLight[i];
      if (l->lp != NULL)
      {
         //
         // Work out the light now: the bitmap may be gone by the time the screen is shown again
         //
         SUM   s = { Palette(gpScreen), 0, 0, 0, 0, 0 };
         float m, q;
         EachPixel(l->lp, (int)l->x, l->top, MarkGlow, NULL);
         EachPixel(l->lp, (int)l->x, l->top, AddUp, &s);
         l->lp = NULL;
         if (s.n < 4)
         {
            l->radius = 0;
            continue;
         }
         l->x = s.x / s.n;
         m = s.r > s.g ? s.r : s.g; m = m > s.b ? m : s.b;
         q = sqrtf(s.n) / 16; q = q > 1.5f ? 1.5f : q;
         l->r = s.r / m * q; l->g = s.g / m * q; l->b = s.b / m * q;
      }
   }
   g_fScene = TRUE;
}

//
// How much of light l reaches the ground at x, y (0..1), given who stands in between
//
static float
Visible(
   const LIGHT *l, float x, float y, const int *rgi, int n
)
{
   float dx = x - l->x, dy = (y - l->y) * 2, d2 = dx * dx + dy * dy, v = 1;
   int   k;

   for (k = 0; k < n; k++)
   {
      const ACTOR *a = &g_rgActor[rgi[k]];
      float ox = a->fx - l->x, oy = (a->fy - l->y) * 2, t, ex, ey, e2, len, s;
      t = (ox * dx + oy * dy) / (d2 + 0.01f);
      if (t <= 0 || t >= 1)
      {
         continue;
      }
      ex = t * dx - ox; ey = t * dy - oy; e2 = ex * ex + ey * ey;
      if (e2 >= a->r * a->r || (x - a->fx) * (x - a->fx) + (y - a->fy) * (y - a->fy) * 4 < a->r * a->r)
      {
         continue;
      }
      len = (1 - t) * sqrtf(d2);
      s = (1 - e2 / (a->r * a->r)) * 1.8f;
      s = (s > 1 ? 1 : s) * (1 - len / (a->h * 3.0f));
      if (s > 0)
      {
         v *= 1 - s * 0.95f;
      }
   }
   return v;
}

static VOID
Blur(
   float *p
)
{
   static float t[GW * GH * 3];
   int i, x, y, c, k;
   for (i = 0; i < 2; i++)
   {
      for (y = 0; y < GH; y++) for (x = 0; x < GW; x++) for (c = 0; c < 3; c++)
      {
         float s = 0;
         for (k = -2; k <= 2; k++) if (x + k >= 0 && x + k < GW) s += p[(y * GW + x + k) * 3 + c];
         t[(y * GW + x) * 3 + c] = s / 5;
      }
      for (y = 0; y < GH; y++) for (x = 0; x < GW; x++) for (c = 0; c < 3; c++)
      {
         float s = 0;
         for (k = -2; k <= 2; k++) if (y + k >= 0 && y + k < GH) s += t[((y + k) * GW + x) * 3 + c];
         p[(y * GW + x) * 3 + c] = s / 5;
      }
   }
}

//
// What to show instead of lpScreen: the same picture, lit. lpScreen itself if there is no scene.
//
SDL_Surface *
ARPG_LightScreen(
   SDL_Surface *lpScreen
)
{
   static float      rgLit[W * H * 3], rgBloom[GW * GH * 3];
   static const float amb[3] = { 0.44f, 0.50f, 0.70f };
   static BYTE       rgOver[W * H];   // 1 = drawn over the scene
   const SDL_Color  *pal;
   int               i, j, k, x, y, c, nDiff = 0;

   if (!g_fScene || !ARPG_LightEnabled() || lpScreen->pixels == NULL)
   {
      return lpScreen;
   }
   for (y = 0; y < H; y++)
   {
      const BYTE *s = (BYTE *)lpScreen->pixels + y * lpScreen->pitch;
      for (x = 0; x < W; x++) nDiff += rgOver[y * W + x] = (s[x] != g_rgScene[y * W + x]);
   }
   if (nDiff > W * H * 45 / 100)
   {
      return lpScreen;   // a menu or a picture has replaced the scene
   }
   //
   // A portrait may happen to have the color of the scene behind it here and there
   //
   for (y = 1; y < H - 1; y++) for (x = 1; x < W - 1; x++)
   {
      const BYTE *o = &rgOver[y * W + x];
      if (!(*o & 1) && (o[-W - 1] & 1) + (o[-W] & 1) + (o[-W + 1] & 1) + (o[-1] & 1) + (o[1] & 1) +
         (o[W - 1] & 1) + (o[W] & 1) + (o[W + 1] & 1) >= 5)
      {
         rgOver[y * W + x] = 2;
      }
   }
   if (g_lpLit == NULL && (g_lpLit = SDL_CreateRGBSurface(SDL_SWSURFACE, W, H, 32,
      0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)) == NULL)
   {
      return lpScreen;
   }
   pal = Palette(lpScreen);

   for (i = 0; i < W * H; i++) for (c = 0; c < 3; c++) rgLit[i * 3 + c] = amb[c];

   for (k = 0; k < g_nLight; k++)
   {
      LIGHT l = g_rgLight[k];
      int   rgi[MAX_ACTORS], n = 0, x0, x1, y0, y1;
      float rgv[MAX_ACTORS];

      if (l.radius <= 0)
      {
         continue;
      }
      for (i = 0; i < g_nActor; i++)
      {
         float ox = g_rgActor[i].fx - l.x, oy = (g_rgActor[i].fy - l.y) * 2, d2 = ox * ox + oy * oy;
         if (d2 < l.radius * l.radius && d2 > g_rgActor[i].r * g_rgActor[i].r * 1.7f)
         {
            rgi[n++] = i;   // not whoever the light is on
         }
      }
      for (i = 0; i < g_nActor; i++)
      {
         rgv[i] = Visible(&l, g_rgActor[i].fx, g_rgActor[i].fy, rgi, n);
      }
      x0 = (int)(l.x - l.radius); x1 = (int)(l.x + l.radius);
      y0 = 0; y1 = (int)(l.y + l.radius / 2);
      x0 = x0 < 0 ? 0 : x0; x1 = x1 >= W ? W - 1 : x1; y1 = y1 >= H ? H - 1 : y1;
      for (y = y0; y <= y1; y++)
      {
         for (x = x0; x <= x1; x++)
         {
            float px = (float)x, py = (float)y, dx, dy, d2, f;
            j = g_rgOwner[y * W + x];
            if (j)
            {
               py = g_rgActor[j - 1].fy;   // lit where the feet are
            }
            dx = px - l.x; dy = (py - l.y) * 2; d2 = (dx * dx + dy * dy) / (l.radius * l.radius);
            if (d2 >= 1)
            {
               continue;
            }
            f = (1 - d2) * (1 - d2);
            if (j)
            {
               const ACTOR *a = &g_rgActor[j - 1];
               float nx = (px - a->fx) / (a->w * 0.5f), lx = (l.x - a->fx) / 40;
               lx = lx > 1 ? 1 : lx < -1 ? -1 : lx;
               f *= rgv[j - 1] * (1 + 0.55f * nx * lx);   // brighter on the side facing the light
            }
            else if (n > 0)
            {
               f *= Visible(&l, px, py, rgi, n);
            }
            rgLit[(y * W + x) * 3] += l.r * f;
            rgLit[(y * W + x) * 3 + 1] += l.g * f;
            rgLit[(y * W + x) * 3 + 2] += l.b * f;
         }
      }
   }

   memset(rgBloom, 0, sizeof(rgBloom));
   for (i = 0; i < W * H; i++)
   {
      if (g_rgGlow[i])
      {
         float *b = &rgBloom[((i / W / 4) * GW + i % W / 4) * 3];
         const SDL_Color *q = &pal[g_rgScene[i]];
         b[0] += q->r / 16.0f; b[1] += q->g / 16.0f; b[2] += q->b / 16.0f;
      }
   }
   Blur(rgBloom);

   for (y = 0; y < H; y++)
   {
      const BYTE *s = (BYTE *)lpScreen->pixels + y * lpScreen->pitch;
      Uint32     *d = (Uint32 *)((BYTE *)g_lpLit->pixels + y * g_lpLit->pitch);
      float       v = (y - 1.5f) / 4;
      int         gy = v < 0 ? 0 : v >= GH - 1 ? GH - 2 : (int)v;
      v = v < 0 ? 0 : v - gy > 1 ? 1 : v - gy;
      for (x = 0; x < W; x++)
      {
         const SDL_Color *q = &pal[s[x]];
         const BYTE       rg[3] = { q->r, q->g, q->b };
         float            u = (x - 1.5f) / 4;
         int              gx = u < 0 ? 0 : u >= GW - 1 ? GW - 2 : (int)u, o[3];
         i = y * W + x;
         if (rgOver[i])
         {
            d[x] = 0xFF000000 | (q->r << 16) | (q->g << 8) | q->b;
            continue;
         }
         u = u < 0 ? 0 : u - gx > 1 ? 1 : u - gx;
         for (c = 0; c < 3; c++)
         {
            const float *b = &rgBloom[(gy * GW + gx) * 3 + c];
            float glow = (b[0] * (1 - u) + b[3] * u) * (1 - v) + (b[GW * 3] * (1 - u) + b[GW * 3 + 3] * u) * v;
            float f = g_rgGlow[i] ? 1.15f : rgLit[i * 3 + c];
            float z = rg[c] * (f > 1.9f ? 1.9f : f) + glow * 0.6f;
            z = z > 200 ? 200 + (z - 200) * 0.35f : z;   // soft highlights
            o[c] = z > 255 ? 255 : (int)z;
         }
         d[x] = 0xFF000000 | (o[0] << 16) | (o[1] << 8) | o[2];
      }
   }
   return g_lpLit;
}
