import simd

/// 一跳的时间和云。只在开跳时定一次：太阳方向、天空和云的光照、云的分布都在启动时预算
/// （SceneRenderer.precompute），中途不变。默认（白天、原来那套云）就是改之前的样子。
/// 时间是开始窗口里选的（记住）；云每跳随机换一档云量（Reddit 上玩家的建议：换个时间、云多一点、有时晴天）
struct Ambience: Sendable, Equatable {
    enum TimeOfDay: Int, CaseIterable, Sendable {
        case morning, day, evening
    }

    /// 一套云：传给 Freefall.metal 的 generateWeather。
    /// seed 加在这一关的噪声种子上（积云换一批位置），bias 加在小积云、大积云的门槛上（正 = 更多，负 = 更晴）。
    /// towerBearing：那座积云塔挪到哪个方位（弧度，0 = 起跳时面朝的正前方，正 = 往右；离起跳点的距离照这一关原来的）。
    /// nil = 这一关原来的位置。每跳随机一个（AppModel.jumpAmbience）：不然开跳时眼前总是同一座塔。
    /// 会下雨的碎积云层不动（雨、淋湿手套按那层算，CPU 上也有一份）
    struct CloudSet: Sendable, Equatable {
        var seed: UInt32
        var bias: Float
        var towerBearing: Float? = nil
        static let original = CloudSet(seed: 0, bias: 0)

        /// 塔随机挪的范围：正前方左右各 110° 以内。后面不放：左后方是会下雨的碎积云层，
        /// 正后方是舱里等着时飞机飞过的那一条（等得越久出舱点越往后），塔放那里会在舱里、出舱时一头扎进塔里
        static let towerBearingRange: ClosedRange<Float> = -110 * .pi / 180 ... 110 * .pi / 180
    }

    var time: TimeOfDay = .day
    var clouds: CloudSet = .original

    /// 太阳（世界方向，指向太阳）。白天是原来的：
    /// 环礁、天空之城：仰角 32°，在起跳那一刻你面朝方向的左前方 25°（迎光看云有亮边，回头看是顺光的白云）。
    /// 地形关：仰角 50°，从山谷上游的左后方顺着谷照下来——低的太阳横着照进山谷，两边的山会把整个谷底挡在影子里。
    /// 清晨、黄昏：太阳贴着地平线（2.5°、2°），方位往两边转开，伞下朝靶飞时在侧面，不正对着靶晃眼。
    /// 颜色靠大气自己算（太阳越低，阳光穿过的空气越厚，蓝光散掉，剩下橙红色），早晚再各加一层白平衡（whiteBalance）。
    /// 一开始用的 14°、5.5° 在头显里和白天分不出来（Mac 上出图对比也只是影子方向变了），所以压得这么低。
    /// 清晨试过 1.5°：自由落体还好，伞下地形关平均亮度只有白天的六分之一、海岛的靶几乎找不到，曝光加到 3 也没亮多少
    /// （暗是因为几乎没有直射光，不是曝光不够）；2.5° 伞下亮了六成，仍比黄昏暗 25~30%。
    /// 再低就不行：太阳到了地平线以下，这套大气只剩天光，整片发黑，环礁的礁缘还会出一圈破图（试过 -1°）。
    /// 地形关伞下谷底会在山影里，暗一些，靶还看得见，这正是早晚的样子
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
        case .morning: (-70 * deg, 2.5 * deg)
        case .day: (0, dayElevation)
        case .evening: (65 * deg, 2 * deg)
        }
        let c = cos(turn), s = sin(turn)
        let h = SIMD2(base.x * c - base.y * s, base.x * s + base.y * c)
        return simd_normalize(SIMD3(h.x * cos(elevation), sin(elevation), h.y * cos(elevation)))
    }

    /// 每关的几套云（第 0 套是原来那套）。按云量分档：bias -0.3 晴天（只剩零星几朵）、-0.15 少云、0 正常（几个种子）、0.1 多云。
    /// 每跳先抽一档、不和上一跳同档，再在档里抽一套（见 AppModel.jumpAmbience）：
    /// 只换种子的几套云量一样，连跳几次看不出差别，所以按云量换档，换种子只是让同一档也不重样。
    /// 高山、雪山满地是雪，零星几朵积云多一点少一点几乎看不出来，那两关的变化主要靠时间。
    /// 每套都用 render-check 出图看过（伞下朝靶看不被挡）、按云最多的三个镜头量过 GPU 耗时，
    /// 比原来那套贵 10% 以上的不要（这台 Mac 上的抖动大约 ±10%）。所以各关数量不一样：
    /// 火山的天本来就让给烟柱，加一点云就贵 15%，只留得下两套；天空之城岛下面的积云就是云海，不要晴天
    static func cloudSets(for scene: JumpScene) -> [CloudSet] {
        let pairs: [(UInt32, Float)] = switch scene {
        case .atoll: [(11, 0), (37, 0), (53, 0), (37, 0.1), (11, -0.15), (23, -0.3)]
        case .grassland: [(23, 0), (53, 0), (11, 0.1), (0, -0.15), (23, -0.3)]
        case .alpine: [(11, 0), (37, 0), (0, -0.15), (53, -0.3)]
        case .snow: [(37, 0), (53, 0), (0, -0.15), (23, -0.3)]
        case .island: [(23, 0), (53, 0), (37, 0.1), (0, -0.15), (53, -0.3)]
        case .volcano: [(53, 0), (0, -0.15), (23, -0.3)]
        case .sky: [(11, 0), (53, 0), (37, 0.1), (0, -0.15)]
        }
        return [.original] + pairs.map { CloudSet(seed: $0.0, bias: $0.1) }
    }

    /// 白平衡（曝光之后、tonemap 之前逐通道乘）。太阳都贴着地平线的时候，大气算出来的早晚是同一种橙色，
    /// 只差影子朝哪边，分不出来。照片里分早晚靠的是色调：清晨冷（云偏粉紫、海和地面偏蓝灰）、黄昏暖（金黄、褐）。白天不动。
    /// 0.86/0.95/1.2 那一档环礁、雪山分得开，草原、高山、海岛的卡片还像，所以拉到现在这么大
    var whiteBalance: SIMD3<Float> {
        switch time {
        case .morning: SIMD3(0.8, 0.94, 1.32)
        case .day: SIMD3(1, 1, 1)
        case .evening: SIMD3(1.1, 1.0, 0.8)
        }
    }

    /// 曝光倍数：太阳低的时候照度小（穿过的空气厚、斜着照），像相机一样开大一点光圈，免得整片发黑。
    /// 不补满：早晚本来就该比中午暗、偏暖（以前补得太多，暗下来这个最明显的信号也被补掉了）
    var exposureScale: Float {
        switch time {
        case .morning: 1.8
        case .day: 1
        case .evening: 2.6
        }
    }
}
