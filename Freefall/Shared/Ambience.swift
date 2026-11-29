import simd

/// 一跳的时间和云。只在开跳时定一次：太阳方向、天空和云的光照、云的分布都在启动时预算
/// （SceneRenderer.precompute），中途不变。默认（白天、原来那套云）就是改之前的样子。
/// 时间是开始窗口里选的（记住）；云每跳从这一关挑好的几套里随机抽（Reddit 上玩家的建议：换个时间、云多一点、有时晴天）
struct Ambience: Sendable, Equatable {
    enum TimeOfDay: Int, CaseIterable, Sendable {
        case morning, day, evening
    }

    /// 一套云：传给 Freefall.metal 的 generateWeather。
    /// seed 加在这一关的噪声种子上（积云换一批位置），bias 加在小积云、大积云的门槛上（正 = 更多，负 = 更晴）。
    /// 只动随机撒的积云，那座积云塔和会下雨的碎积云层不动（雨、淋湿手套按那层算，CPU 上也有一份）
    struct CloudSet: Sendable, Equatable {
        var seed: UInt32
        var bias: Float
        static let original = CloudSet(seed: 0, bias: 0)
    }

    var time: TimeOfDay = .day
    var clouds: CloudSet = .original

    /// 太阳（世界方向，指向太阳）。白天是原来的：
    /// 环礁、天空之城：仰角 32°，在起跳那一刻你面朝方向的左前方 25°（迎光看云有亮边，回头看是顺光的白云）。
    /// 地形关：仰角 50°，从山谷上游的左后方顺着谷照下来——低的太阳横着照进山谷，两边的山会把整个谷底挡在影子里。
    /// 清晨、黄昏：太阳低（14°、5.5°），方位往两边转开，伞下朝靶飞时在侧面，不正对着靶晃眼。
    /// 地形关的谷底会有一部分在山影里，这正是早晚的样子
    func sunDirection(for scene: JumpScene) -> SIMD3<Float> {
        let deg = Float.pi / 180
        // 白天的方位角（世界 xz 平面里的方向）和仰角
        let base: SIMD2<Float>
        let dayElevation: Float
        if scene.hasTerrain {
            base = simd_normalize(SIMD2<Float>(-0.888, 0.460))
            dayElevation = 50 * deg
        } else {
            let azimuth: Float = -25 * deg
            base = SIMD2(sin(azimuth), -cos(azimuth))
            dayElevation = 32 * deg
        }
        let (turn, elevation): (Float, Float) = switch time {
        case .morning: (-70 * deg, 14 * deg)
        case .day: (0, dayElevation)
        case .evening: (65 * deg, 5.5 * deg)
        }
        let c = cos(turn), s = sin(turn)
        let h = SIMD2(base.x * c - base.y * s, base.x * s + base.y * c)
        return simd_normalize(SIMD3(h.x * cos(elevation), sin(elevation), h.y * cos(elevation)))
    }

    /// 每关的几套云（第 0 套是原来那套），每跳随机抽一套。bias -0.3 的是晴天（只剩零星几朵），0.1 的是多云。
    /// 每套都用 render-check 出图看过（伞下朝靶看不被挡）、按云最多的三个镜头量过 GPU 耗时，
    /// 比原来那套贵 10% 以上的不要（这台 Mac 上的抖动大约 ±10%）。所以各关数量不一样：
    /// 火山的天本来就让给烟柱，加一点云就贵 15%，只留得下两套；天空之城岛下面的积云就是云海，不要晴天
    static func cloudSets(for scene: JumpScene) -> [CloudSet] {
        let pairs: [(UInt32, Float)] = switch scene {
        case .atoll: [(11, 0), (37, 0), (53, 0), (37, 0.1), (23, -0.3)]
        case .grassland: [(23, 0), (53, 0), (11, 0.1), (23, -0.3)]
        case .alpine: [(11, 0), (37, 0), (53, -0.3)]
        case .snow: [(37, 0), (53, 0), (23, -0.3)]
        case .island: [(23, 0), (53, 0), (37, 0.1), (53, -0.3)]
        case .volcano: [(53, 0), (23, -0.3)]
        case .sky: [(11, 0), (53, 0), (37, 0.1)]
        }
        return [.original] + pairs.map { CloudSet(seed: $0.0, bias: $0.1) }
    }

    /// 曝光倍数：太阳低的时候照度小（穿过的空气厚、斜着照），像相机一样开大一点光圈，免得整片发黑。
    /// 不补满：早晚本来就该比中午暗、偏暖
    var exposureScale: Float {
        switch time {
        case .morning: 1.45
        case .day: 1
        case .evening: 2.4
        }
    }
}
