import simd

/// 一跳的时间和云量（开始窗口设置条里选，记住）。只在开跳时读一次：太阳方向、天空和云的光照、云的分布都在启动时预算
/// （SceneRenderer.precompute），中途不变。默认（白天、云量正常）就是改之前的样子。
/// 加这两个选项是 Reddit 上玩家的建议：能换个时间、能多一点云。
struct Ambience: Sendable, Equatable {
    enum TimeOfDay: Int, CaseIterable, Sendable {
        case morning, day, evening
    }

    enum Clouds: Int, CaseIterable, Sendable {
        case few, normal, many

        /// 传给 Freefall.metal 的 generateWeather：加在每关小积云、大积云的门槛上（正 = 更多）。
        /// 只动随机撒的积云，那座积云塔和会下雨的碎积云层不动（雨、淋湿手套按那层算，CPU 上也有一份）
        var bias: Float {
            switch self {
            case .few: -0.3
            case .normal: 0
            case .many: 0.12
            }
        }
    }

    var time: TimeOfDay = .day
    var clouds: Clouds = .normal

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
