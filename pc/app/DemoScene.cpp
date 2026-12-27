#include "app/DemoScene.h"

#include <algorithm>
#include <cmath>

namespace app {
using namespace ui;

namespace {
// Coordinates in a 960 x 540 frame. Cache just the outlines, not a rendered image.
class Shape {
 public:
  explicit Shape(std::initializer_list<Point> points) {
    ComPtr<ID2D1GeometrySink> s;
    if (FAILED(Graphics::get().d2d()->CreatePathGeometry(&path_)) || FAILED(path_->Open(&s))) return;
    auto p = points.begin();
    s->BeginFigure({p->x, p->y}, D2D1_FIGURE_BEGIN_FILLED);
    while (++p != points.end()) s->AddLine({p->x, p->y});
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(s->Close())) path_.Reset();
  }
  void fill(Canvas& c, Color color) const { if (path_) c.fillGeometry(path_.Get(), color); }
 private:
  ComPtr<ID2D1PathGeometry> path_;
};

struct Palette {
  unsigned sky, horizon, haze, sun, distant, hills, mid, water, foreground, tower;
};
constexpr Palette grades[] = {
    {0x20475e, 0xf8c88b, 0xf69362, 0xffedb5, 0xb07a72, 0x645b67, 0x263e50, 0x176073, 0x0f2633, 0xedd5a8},
    {0x132341, 0xf4907a, 0xc45e65, 0xffd395, 0x975574, 0x4b4267, 0x292e51, 0x325682, 0x121930, 0xffb487},
    {0x143f50, 0xaedacc, 0x56a5aa, 0xfff9d2, 0x619598, 0x376974, 0x20525e, 0x177b82, 0x0c303f, 0xebf0d0},
    {0x181b36, 0x656f97, 0x4e608c, 0xfff6d0, 0x414e71, 0x2a3659, 0x1c2a43, 0x334f75, 0x0d182b, 0x889dbd},
};

void pine(Canvas& c, float x, float y, float height, Color color) {
  static const Shape tree{{0,0},{-9,24},{-4,22},{-14,40},{-7,37},{-16,53},{-7,51},{-19,72},{-9,68},
                          {-23,87},{-3,83},{-2,100},{3,100},{4,83},{21,88},{10,72},{18,74},{8,54},
                          {14,57},{7,39},{12,42},{5,23},{8,25}};
  c.pushTransform(D2D1::Matrix3x2F::Scale(height / 100, height / 100) *
                  D2D1::Matrix3x2F::Translation(x, y - height));
  tree.fill(c, color);
  c.popTransform();
}

void lighthouse(Canvas& c, Color shade, Color light, bool detailed) {
  static const Shape tower{{675,286},{684,166},{710,166},{721,286}};
  static const Shape sunward{{675,286},{684,166},{699,166},{699,286}};
  static const Shape band{{681,216},{682,197},{712,197},{714,216}};
  static const Shape roof{{676,146},{697,134},{718,146}};
  static const Shape cabin{{719,284},{719,258},{736,246},{782,246},{798,258},{798,284}};
  static const Shape slate{{714,259},{734,244},{782,244},{802,259}};
  cabin.fill(c, shade);
  c.fillRect({719,258,31,26}, light);
  slate.fill(c, Color::rgb(0x96443a));
  c.fillRect({728,266,8,18}, shade);
  tower.fill(c, mix(shade, light, .29f));
  sunward.fill(c, light);
  band.fill(c, Color::rgb(0xb14a3e));
  c.fillRect({698,197,14,19}, shade.withAlpha(.37f));
  for (float y : {181.f, 226.f, 258.f}) c.fillRect({693,y,4,9}, shade);
  c.fillRect({676,164,42,5}, shade);
  c.fillRect({683,144,28,20}, shade);
  c.fillRect({686,147,22,14}, Color::rgb(0xffb45b));
  roof.fill(c, shade);
  c.fillRect({696,123,2,14}, shade);
  c.fillCircle({697,123}, 2.5f, shade);
  if (!detailed) return;
  for (float x : {676.f, 682.f, 689.f, 697.f, 705.f, 712.f, 718.f}) c.fillRect({x,156,1,10}, shade);
  c.fillRect({675,155,44,1.5f}, shade);
  c.fillRadial({655,115,82,82}, 0, {696,154}, 41, 41,
               {{0,Color::rgb(0xfff9cd)},{.16f,Color::rgb(0xffce83,.5f)},{1,Color::rgb(0xffaa44,0)}});
}
}  // namespace

void drawDemoScene(Canvas& c, Rect f, int shot, double time) {
  if (f.empty()) return;
  bool detail = f.w > 200;
  const auto& g = grades[shot & 3];
  auto rgb = [](unsigned value) { return Color::rgb(value); };
  auto front = rgb(g.foreground), sun = rgb(g.sun), shore = rgb(g.mid);
  float t = static_cast<float>(std::fmod(std::max(0., time), 300.));
  c.pushClip(f);
  float scale = std::max(f.w / 960, f.h / 540);
  c.pushTransform(D2D1::Matrix3x2F::Translation(-480, -270) * D2D1::Matrix3x2F::Scale(scale, scale) *
                  D2D1::Matrix3x2F::Translation(f.cx(), f.cy()));
  Rect sky{0,0,960,325};
  c.fillLinear(sky, 0, {0,0}, {0,319}, {{0,rgb(g.sky)}, {.77f,rgb(g.horizon)}, {1,rgb(g.haze)}});
  Point center{302 + 65 * std::sin(t * .023f), 184 + 47 * std::sin(t * .019f + .3f) + 7 * (shot & 1)};
  c.fillRadial(sky, 0, center, 375, 235,
               {{0,sun.withAlpha(.88f)},{.42f,rgb(g.horizon).withAlpha(.55f)},{1,rgb(g.horizon).withAlpha(0)}});
  c.fillCircle(center, (shot & 3) == 3 ? 32.f : 50.f, sun);
  if (detail) {
    static const Shape cloud{{0,7},{31,5},{63,6},{78,1},{109,0},{138,4},{158,4},{224,9},{142,10},
                             {122,8},{86,12},{42,10}};
    for (int i = 0; i < 9; ++i) {
      float x = std::fmod(i * 413.f + t * .6f, 1100.f) - 150;
      float y = 57 + std::fmod(i * 41.f, 146.f);
      c.pushTransform(D2D1::Matrix3x2F::Translation(x,y));
      cloud.fill(c, sun.withAlpha(.12f + (i % 3) * .07f));
      c.popTransform();
    }
  }
  static const Shape skyline{{0,169},{70,211},{114,207},{190,249},{223,237},{239,238},{277,265},{344,243},
      {392,264},{419,261},{470,236},{515,251},{578,215},{606,231},{630,217},{683,243},{734,212},{803,225},
      {858,185},{883,191},{960,145},{960,331},{0,331}};
  static const Shape ridge{{0,203},{63,227},{93,225},{114,240},{173,252},{218,263},{293,272},{345,302},
      {416,294},{435,281},{483,284},{540,261},{571,273},{655,248},{752,276},{801,242},{887,224},{960,204},
      {960,330},{0,330}};
  static const Shape headland{{0,235},{47,254},{95,271},{106,267},{140,277},{172,283},{188,295},{223,299},
      {236,314},{258,319},{0,320}};
  skyline.fill(c, rgb(g.distant));
  ridge.fill(c, rgb(g.hills));
  c.fillLinear({0,251,960,66},0,{0,251},{0,317},{{0,rgb(g.haze).withAlpha(0)},{1,rgb(g.horizon).withAlpha(.48f)}});
  headland.fill(c, shore);
  Rect sea{0,317,960,223};
  c.fillLinear(sea,0,{0,317},{0,540},{{0,rgb(g.horizon)}, {.26f,rgb(g.water)}, {1,front}});
  c.fillRadial(sea,0,{center.x,317},215,222,
               {{0,sun},{.6f,rgb(g.haze).withAlpha(.54f)},{1,rgb(g.horizon).withAlpha(0)}});
  unsigned seed = 71;
  auto random = [&] {
    seed = 1664525u * seed + 1013904223u;
    return (seed >> 8) / 16777216.f;
  };
  int glints = detail ? 140 : 18;
  for (int i = 0; i < glints; ++i) {
    float depth = random(), w = (6 + 40 * random()) * (depth + .5f);
    float x = center.x + (22 + 160 * depth) * (random() - .5f) + std::sin(i + t * .9f) * 14;
    c.fillRect({x - w * .5f, 317 + depth * 212, w, .9f + 2 * depth}, sun.withAlpha(.77f - .6f * depth));
    if (detail) c.fillRect({960 * random(), 320 + random() * 217, w, 1.5f}, shore.withAlpha(.31f));
  }
  if (detail) {
    static const Shape gull{{0,0},{4,-1},{12,1},{17,4},{22,0},{30,-2},{35,-2},{28,0},{20,4},{17,8},{11,4}};
    for (int i = 0; i < 5; ++i) {
      float k = .36f + .18f * (i % 3);
      c.pushTransform(D2D1::Matrix3x2F::Scale(k,k) *
                      D2D1::Matrix3x2F::Translation(377 + 36.f * i + 32 * std::sin(.062f*t),
                                                   127 + ((i*47) % 56) + 9 * std::cos(t * .15f + i)));
      gull.fill(c, shore);
      c.popTransform();
    }
    float sail = 152 + std::fmod(t * 3.8f, 295.f);
    c.pushTransform(D2D1::Matrix3x2F::Translation(sail, 376));
    static const Shape canvas{{0,-44},{-16,-6},{0,-7}};
    static const Shape hull{{-20,-4},{19,-4},{14,1},{-15,1}};
    canvas.fill(c, sun);
    hull.fill(c, front);
    c.fillRect({0,-47,1.5f,45}, front);
    c.fillRect({-14,4,36,1.7f}, shore.withAlpha(.7f));
    c.popTransform();
  }
  static const Shape cliff{{524,357},{547,343},{555,330},{592,324},{609,306},{631,301},{657,277},{728,277},
      {778,271},{805,276},{865,244},{874,257},{903,253},{960,228},{960,466},{862,441},{813,422},
      {757,422},{708,389},{682,391},{636,378},{628,365},{579,365}};
  static const Shape rock{{526,357},{580,343},{603,330},{635,305},{680,288},{660,309},{627,323},{633,332},{573,354}};
  static const Shape rock2{{609,360},{670,327},{679,308},{707,304},{671,332},{660,353}};
  if (detail) {
    for (int i = 0; i < 32; ++i) {
      float x = 782 + random() * 192;
      pine(c, x, 293 - (x - 782) * .19f, 26 + random() * 76, shore);
    }
  }
  lighthouse(c, front, rgb(g.tower), detail);
  cliff.fill(c, shore);
  rock.fill(c, rgb(g.distant).withAlpha(.65f));
  rock2.fill(c, front.withAlpha(.54f));
  static const Shape land{{0,455},{32,458},{107,489},{141,493},{207,534},{286,540},{391,540},{470,518},
      {551,484},{630,476},{671,446},{735,431},{772,402},{811,394},{842,351},{911,329},{960,297},{960,540},{0,540}};
  land.fill(c,front);
  if (detail) {
    for (int i = 0; i < 55; ++i) {
      float x = random() * 260;
      pine(c, 970 - x, 326 + x * .52f, 34 + (260 - x) * random() * .72f, front);
    }
    for (int i = 0; i < 23; ++i) {
      float x = random() * 180;
      pine(c, x, 463 + x * .38f, 27 + random() * (190 - x) * .64f, front);
    }
    pine(c,53,485,173,front);
    pine(c,913,390,228,front);
    pine(c,864,405,171,front);
  } else {
    pine(c,35,480,161,front);
    pine(c,911,393,230,front);
    pine(c,850,417,185,front);
  }
  c.popTransform();
  c.popClip();
}

}  // namespace app
