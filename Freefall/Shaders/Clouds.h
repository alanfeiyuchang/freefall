#pragma once
#include "Common.h"
#include "Atmosphere.h"
#include "TerrainField.h"

// 体积云：思路照 Schneider 的 Nubis（地平线：零之曙光），用三张预先生成的纹理拼出密度场：
//   天气图（2D，平铺 64 km）：r 覆盖率，g 云顶高度，b 云底高度。决定哪里有云、多高。
//   形状噪声（128³）：Perlin-Worley，把天气图里一团团的覆盖率侵蚀成花椰菜一样的积云。
//   细节噪声（32³）：Worley，再啃出边缘的小卷和丝。
// 光照：朝太阳走 6 步估光学深度，Wrenninge 的多次散射八度近似，加环境光（上方天空、下方海面反光）。
// 云坐标 = 舞台坐标 + 你在云坐标里的水平位置（F.ground.xz）：机舱里飞机以 70 m/s 掠过云层，出舱后惯性滑行，
// 开伞后往前飞。没有单独的风：人和云都随风漂，相对位置不受风影响。
// 单位：米。地球半径和大气模型的地面一致（6360 km），云层和海面都是同心球壳。

#define EARTH_R 6360000.0f
#define CLOUD_MIN_H 1000.0f
#define CLOUD_MAX_H 8600.0f
#define WEATHER_TILE 64000.0f
#define BASE_NOISE_SIZE 2600.0f
#define DETAIL_NOISE_SIZE 420.0f
#define CLOUD_FAR 160000.0f
// 地形高度图：地面坐标 ±32 km（Terrain.h）
#define TERRAIN_MAP_SIZE 64000.0f

// 环礁：一张 16 km 见方的图，中心在你自由落体位置的右前方约 3.8 km（地面坐标，见 generateAtoll）。
// 伞降往正前方飞八百多米，中途越过礁缘和一座小沙洲，最后在潟湖上空（tools/render-check 的 maps 模式能画出路线）。
#define ATOLL_CENTER float2(1800.0f, -3350.0f)
#define ATOLL_SIZE 16000.0f
#define ATOLL_MAX_DEPTH 60.0f

// 着陆的白沙洲和靶（必须和 Swift 的 LandingZone.atoll 一致：中心、半轴、朝向 0.5 弧度、靶心、半径）
#define SANDBAR_CENTER float2(405.0f, -640.0f)
#define SANDBAR_AXES float2(170.0f, 95.0f)
#define SANDBAR_COS 0.87758f
#define SANDBAR_SIN 0.47943f
#define TARGET_CENTER float2(380.0f, -620.0f)
#define TARGET_RADIUS 20.0f
#define TARGET_BULLSEYE 3.0f

// 会下雨的那片碎积云层：云坐标里沿飞机航线（z）拉长的一片椭圆，云底约 2,400 米、云顶约 3,200 米。
// 不管在舱里等多久再跳（等得越久出舱点在云坐标里越往 +z），下落都会从它里面或边上穿过去。
// 必须和 Swift 的 JumpTimeline.deckCenter / deckAxes / rain(at:altitude:) 一致。
#define DECK_CENTER float2(-450.0f, 400.0f)
#define DECK_AXES float2(800.0f, 1700.0f)

static inline float deckMask(float2 cloudXZ) {
    float2 d = (cloudXZ - DECK_CENTER) / DECK_AXES;
    return exp(-dot(d, d));
}

/// 雨的竖直分布：云里就开始下（3,200 → 2,600 米渐强），云底以下最大，往下渐渐蒸发（2,100 → 1,500 米渐弱）
static inline float rainProfile(float h) {
    return smoothstep(3200.0f, 2600.0f, h) * smoothstep(1500.0f, 2100.0f, h);
}

struct Weather { float coverage; float base; float top; float columnar; };

/// offset：云层整体抬高多少米（地形场景按着陆区的海拔抬，雪山里的云在 5 km 以上）
static inline Weather sampleWeather(float2 xz, texture2d<float> weather, float offset = 0.0f) {
    float4 w = weather.sample(linearRepeat, xz / WEATHER_TILE + 0.5f, level(0));
    Weather o;
    o.coverage = w.r;
    o.top = mix(1500.0f, CLOUD_MAX_H, w.g) + offset;
    o.base = mix(CLOUD_MIN_H, 3500.0f, w.b) + offset;
    o.columnar = w.a;
    return o;
}

/// 密度 0..1（再乘消光系数才是每米的消光）。detail = false 只用形状噪声，便宜，用来粗步探路和算远处的光。
static inline float cloudDensity(float3 p, Weather w, texture3d<float> baseTex, texture3d<float> detailTex,
                                 bool detail, float coverageBias) {
    float h = p.y;
    if (h <= w.base || h >= w.top) return 0.0f;
    float hf = (h - w.base) / (w.top - w.base);
    // 平底；普通积云上半截开始收，浓积云（高塔）上下差不多粗、只在顶上收圆。
    // 圆顶的大形状主要来自天气图里半球形的云顶高度，这里只是让顶部的覆盖率再收一收。
    float dome = pow(saturate((1.0f - hf) * 2.0f), 0.6f);
    float column = pow(saturate((1.0f - hf) * 3.5f), 0.5f);
    float profile = saturate(hf * 12.0f) * mix(dome, column, w.columnar);
    float coverage = saturate(w.coverage + coverageBias) * profile;
    if (coverage <= 0.002f) return 0.0f;

    float4 n = baseTex.sample(linearRepeat, p / BASE_NOISE_SIZE, level(0));
    float lowFbm = n.g * 0.625f + n.b * 0.25f + n.a * 0.125f;
    float base = remap(n.r, lowFbm - 1.0f, 1.0f, 0.0f, 1.0f);
    float shape = saturate(remap(base, 1.0f - coverage, 1.0f, 0.0f, 1.0f));
    if (!detail || shape <= 0.0f) return shape;

    float3 d = detailTex.sample(linearRepeat, p / DETAIL_NOISE_SIZE, level(0)).rgb;
    float detailFbm = d.r * 0.625f + d.g * 0.25f + d.b * 0.125f;
    float erosion = mix(detailFbm, 1.0f - detailFbm, saturate(hf * 6.0f));   // 底部丝状，上面一团团
    // 最后拉一下对比：边缘从「几百米的渐变」收窄到几十米，云的轮廓才利落
    return saturate(remap(shape, erosion * 0.45f, 1.0f, 0.0f, 1.0f) * 2.5f);
}

/// 从高 ch、方向天顶角余弦 mu 出发的视线，和半径 EARTH_R + sh 的球面的两个交点（米，从小到大）。没交点返回 (-1,-1)。
/// 地球半径 6.36e6 米，直接套公式会抵消掉精度，这里用 r² - rs² = (ch - sh)(2R + ch + sh) 和不相消的求根写法。
static inline float2 sphereHits(float ch, float mu, float sh) {
    float r = EARTH_R + ch;
    float b = r * mu;
    float c = (ch - sh) * (2.0f * EARTH_R + ch + sh);
    float disc = b * b - c;
    if (disc < 0.0f) return float2(-1.0f);
    float s = sqrt(disc);
    float q = b >= 0.0f ? -(b + s) : (s - b);
    if (q == 0.0f) return float2(0.0f);
    float t0 = q, t1 = c / q;
    return float2(min(t0, t1), max(t0, t1));
}

/// 沿视线走 t 米后的海拔（考虑地球曲率）。
static inline float heightAt(float ch, float mu, float t) {
    float r = EARTH_R + ch;
    float x = t * (2.0f * r * mu + t);
    return ch + x / (sqrt(r * r + x) + r);
}

static inline float henyeyGreenstein(float cosT, float g) {
    float g2 = g * g;
    return (1.0f - g2) / (4.0f * PI * pow(max(1.0f + g2 - 2.0f * g * cosT, 1e-4f), 1.5f));
}

static inline float cloudPhase(float cosT, float k) {
    return mix(henyeyGreenstein(cosT, -0.2f * k), henyeyGreenstein(cosT, 0.8f * k), 0.75f);
}

struct CloudMaps {
    texture3d<float> base;
    texture3d<float> detail;
    texture2d<float> weather;
    texture2d<float> topMax;     // 附近最高的云顶（见 computeCloudTopMax）
    float offset;                // 云层整体抬高多少米
    float terrainDistance;       // 视线碰到地形的距离（米）：只算地形前面的云（没有地形是很大的数）
    float2 landShift;            // 地面坐标 - 云坐标（火山的烟柱长在地面上）
    int scene;
    float time;
};

/// 火山的烟柱：TerrainField.h 的形状（和 CPU 判断冲没冲进去用的一样）× 往上翻滚的噪声。只有火山这一关有。
static inline float plumeCloud(float3 p, CloudMaps maps) {
    if (maps.scene != SCENE_VOLCANO) return 0.0f;
    float2 g = p.xz + maps.landShift;
    // 第一版是一根直的圆锥乘一层噪声（只调浓淡、不啃轮廓）：边缘光滑、半透明，像探照灯的光柱。
    // 现在：轴线和粗细按高度一节节晃（一团团往上翻的烟团，跟着时间往上走），再用噪声把轮廓啃出菜花状的鼓包，
    // 啃剩下的密度很快到顶——里面是实的、不透明的火山灰。（只改画出来的样子；冲进烟柱的判定还是用那根直锥）
    float rise = p.y - maps.time * 14.0f;
    float above = p.y - (CONE_TOP - 40.0f);
    if (above < 0.0f || above > 3200.0f) return 0.0f;
    float radius = (90.0f + 0.22f * above) * (1.0f + 0.15f * sin(rise / 140.0f));
    float2 axis = CONE_CENTER + PLUME_DRIFT * above + 0.12f * radius * float2(sin(rise / 170.0f), cos(rise / 230.0f));
    float dd = length(g - axis) / radius;
    float shape = saturate(1.0f - dd * dd) * tSmooth(3200.0f, 1800.0f, above);
    if (shape <= 0.0f) return 0.0f;
    float n = maps.base.sample(linearRepeat, float3(g.x / 420.0f, rise / 300.0f, g.y / 420.0f), level(0)).r;
    // 喷口附近烟柱只有一两百米粗，420 米一圈的噪声啃不动它：再叠一层小的
    n = 0.62f * n + 0.38f * maps.base.sample(linearRepeat, float3(g.x / 130.0f, (rise - maps.time * 6.0f) / 110.0f, g.y / 130.0f), level(0)).r;
    float d = shape - (1.0f - n) * 0.6f;
    if (d <= 0.0f) return 0.0f;
    return saturate(d * 4.0f) * mix(2.4f, 1.0f, saturate(above / 2400.0f));
}

/// 这一点离烟柱近不近（步进的时候别一步跨过去）
static inline bool nearPlume(float3 p, CloudMaps maps) {
    if (maps.scene != SCENE_VOLCANO) return false;
    return length(p.xz + maps.landShift - CONE_CENTER) < 4500.0f && p.y < CONE_TOP + 3300.0f;
}

/// 朝太阳走几步（越走越长）估这一点到云外的光学深度（密度 × 米）。近处 5 步（约 1 km），远处 4 步。
/// x = 全程，y = 只算前两步（约 80 米）：顺便拿来近似环境光遮蔽——凹进去、背着光的地方天光也少。
static inline float2 lightOpticalDepth(float3 p, float3 sunDir, CloudMaps maps, float bias, bool far) {
    float od = 0.0f, near = 0.0f, s = 0.0f, ds = 28.0f;
    int steps = far ? 4 : 5;
    float growth = far ? 2.6f : 2.1f;
    for (int i = 0; i < steps; i++) {
        float3 q = p + sunDir * (s + ds * 0.5f);
        Weather w = sampleWeather(q.xz, maps.weather, maps.offset);
        od += max(cloudDensity(q, w, maps.base, maps.detail, i < 2 && !far, bias), plumeCloud(q, maps)) * ds;
        if (i == 1) near = od;
        s += ds;
        ds *= growth;
    }
    return float2(od, near);
}

struct CloudHit {
    float3 radiance;       // 散射进来的光（已经乘过沿途透射率）
    float transmittance;   // 云整体的透射率
    float depth;           // 按不透明度加权的平均距离（米），算空气透视用
};

/// 云层在这条视线上的范围（米）：x 进云层，y 出云层或碰到云底（不管地形，封顶 CLOUD_FAR）。y <= x 是碰不到云层。
/// 云层 pass 步进用它；叠回画面时用它判断这条视线上的云有没有被地形截短（地形比 y 近才算，见 Freefall.metal 的 cloudsCutBySurface）
static inline float2 cloudRange(float ch, float mu, float off, int scene) {
    // 火山的烟柱从火山口（比云底低）就开始冒，步进的下边界要放到火山口
    float lowH = scene == SCENE_VOLCANO ? min(CLOUD_MIN_H + off, CONE_TOP - 60.0f) : CLOUD_MIN_H + off;
    float2 outer = sphereHits(ch, mu, CLOUD_MAX_H + off);
    float2 inner = sphereHits(ch, mu, lowH);
    float t0, t1;
    if (ch > CLOUD_MAX_H + off) {
        if (outer.y <= 0.0f) return float2(0.0f);
        t0 = max(outer.x, 0.0f);
        t1 = inner.x > 0.0f ? inner.x : outer.y;
    } else if (ch >= lowH) {
        t0 = 0.0f;
        t1 = inner.x > 0.0f ? inner.x : outer.y;
    } else {
        t0 = max(inner.y, 0.0f);
        t1 = outer.y;
    }
    return float2(t0, min(t1, CLOUD_FAR));
}

static CloudHit marchClouds(float3 ro, float3 rd, float jitter, constant FrameUniforms &F,
                            constant AtmosphereConstants &A, CloudMaps maps) {
    CloudHit hit;
    hit.radiance = 0.0f;
    hit.transmittance = 1.0f;
    hit.depth = 0.0f;

    float ch = ro.y, mu = rd.y;
    float2 range = cloudRange(ch, mu, maps.offset, maps.scene);
    if (range.y <= range.x) return hit;
    float off = maps.offset;
    float t0 = range.x, t1 = range.y;
    // 只算地形前面的云：山后面的云被山挡住了（地形的距离来自云层 pass 之前的地形深度预渲染）
    t1 = min(t1, maps.terrainDistance);
    if (t1 <= t0) return hit;

    float3 sunDir = F.sunDirection.xyz;
    float cosT = dot(rd, sunDir);
    float sunPhase = cloudPhase(cosT, 1.0f);
    const float isotropic = 1.0f / (4.0f * PI);
    float quality = F.clouds.y;
    float sigma = F.clouds.z;
    float bias = F.clouds.w;

    float T = 1.0f;
    float3 L = 0.0f;
    float depthSum = 0.0f, weightSum = 0.0f;
    bool fine = false;
    int empty = 0;
    float t = t0 + clamp(t0 * 0.004f, 24.0f, 400.0f) * quality * 3.0f * jitter;

    for (int i = 0; i < 200; i++) {
        if (t >= t1 || T < 0.02f) break;
        float fineStep = clamp(t * 0.004f, 24.0f, 400.0f) * quality;
        float coarseStep = fineStep * 3.0f;
        float3 p = float3(ro.x + rd.x * t + F.ground.x, heightAt(ch, mu, t), ro.z + rd.z * t + F.ground.z);
        Weather w = sampleWeather(p.xz, maps.weather, off);

        if (!fine) {
            // 还在附近所有云顶之上、并且在往下走：直接跳到那个高度（水平最多走 1.4 km，不越过上限图的保护范围）
            float topNear = mix(1500.0f, CLOUD_MAX_H, maps.topMax.sample(linearRepeat, p.xz / WEATHER_TILE + 0.5f,
                                                                         level(0)).r) + 60.0f + off;
            // 平视和往上看的光线也跳（水平走 700 米）：它们在云顶之上只会越走越高。第一版只有往下的光线跳，
            // 平视的一步步挪，几十公里就把 200 步用完了——高云在视平线以上的那截整个丢掉，
            // 齐着视平线削成一块灰色的平板，远处的云层尽头是一堵墙；这条线还跟着人的高度往下滑
            if (p.y > topNear && !nearPlume(p, maps)) {
                float down = mu < -1e-3f ? (p.y - topNear) / -mu : 1e9f;
                float skip = min(down, (mu < -0.02f ? 1400.0f : 700.0f) / max(length(rd.xz), 0.05f));
                t += max(skip, coarseStep);
                continue;
            }
            if (cloudDensity(p, w, maps.base, maps.detail, false, bias) > 0.0f || plumeCloud(p, maps) > 0.0f) {
                fine = true;                       // 碰到云了：退回半步，改用细步
                empty = 0;
                t = max(t - coarseStep * 0.5f, t0);
            } else {
                t += coarseStep;
            }
            continue;
        }

        bool far = t > 15000.0f;              // 15 km 外细节噪声小于一个像素
        float cloudD = cloudDensity(p, w, maps.base, maps.detail, !far, bias);
        float plume = plumeCloud(p, maps);
        float d = max(cloudD, plume);
        if (d > 0.003f) {
            // 烟柱是水汽夹着火山灰：比云暗、偏一点褐
            // （喷口附近是深灰的火山灰，往上水汽凝出来才慢慢变浅；之前整根是和积云一样的雪白）
            bool ash = plume > cloudD;
            float3 albedo = ash ? mix(float3(0.20f, 0.18f, 0.17f), float3(0.55f, 0.53f, 0.52f), saturate((p.y - CONE_TOP) / 2200.0f))
                                : float3(1.0f);
            empty = 0;
            float sigmaE = d * sigma;
            // 朝太阳的那几步用便宜的版本（4 步、不带细节噪声）：15 km 以外，或者这条视线已经被前面的云挡掉八成五
            // ——后面的样本最多只占这个像素的一成五，光算得粗一点看不出来
            float2 lightOD = lightOpticalDepth(p, sunDir, maps, bias, far || T < 0.15f) * sigma;
            float od = lightOD.x;
            // 单次散射（带前向的相函数：逆光看边缘发亮）+ 两级越来越「穿透」的多次散射（各向同性）。
            // 多次散射是云顺光时看起来雪白的原因——只有单次散射的话，前向相函数往回散的光太少，云会发灰发蓝。
            float sunVis = sunPhase * exp(-od)
                         + isotropic * (1.2f * exp(-od * 0.3f) + 0.6f * exp(-od * 0.1f) + 0.25f * exp(-od * 0.03f));
            // 火山灰吸光：多次散射少一半多，背光的一面才真的暗下去
            if (ash) sunVis = sunPhase * exp(-od) + isotropic * (0.5f * exp(-od * 0.3f) + 0.15f * exp(-od * 0.1f));
            float hf = saturate((p.y - w.base) / max(w.top - w.base, 1.0f));
            float3 sun = mix(A.sunAtCloudBase.rgb, A.sunAtCloudTop.rgb, saturate((p.y - 1000.0f) / 8000.0f));
            float occlusion = mix(0.35f, 1.0f, exp(-lightOD.y * 0.5f));
            float3 ambient = (mix(A.groundBounce.rgb, A.skyRadianceAvg.rgb, sqrt(hf)) + sun * 0.004f) * occlusion;
            float3 S = sigmaE * albedo * (sun * sunVis + ambient);
            // 烟柱底下被火山口里的熔岩照得发橙
            // （只照喷口上面百来米，浓的地方才亮：一块块炽热的口袋，不是六百米高的一片桃色）
            if (ash) S += sigmaE * float3(1.6f, 0.35f, 0.05f) * 0.03f * exp(-max(p.y - CONE_TOP, 0.0f) / 45.0f) * pow(saturate(plume / 2.4f), 3.0f);
            float stepT = exp(-sigmaE * fineStep);
            float3 Sint = (S - S * stepT) / sigmaE;   // 一步之内解析积分（Hillaire 2016），步长大也不会亮度失真
            L += T * Sint;
            depthSum += t * T * (1.0f - stepT);
            weightSum += T * (1.0f - stepT);
            T *= stepT;
        } else if (++empty > 6) {
            fine = false;
        }
        t += fineStep;
    }

    hit.radiance = L;
    // 步进在透射率掉到 2% 时就停了：剩下的这 2% 不能留着——云后面的东西（一块块颜色反差很大的农田、地平线）
    // 会淡淡地透出来，在云背阴的暗面上尤其看得出，像是云薄得能看穿。把 2%…100% 重新拉回 0…100%
    hit.transmittance = saturate((T - 0.02f) / 0.98f);
    hit.depth = weightSum > 0.0f ? depthSum / weightSum : t1;
    return hit;
}
