# 新宿决战 · Switch 移植

把 B 站「小玩具」互动游戏《宇宙无敌超级霹雳咒术回战》移植到 Nintendo Switch。

## 游戏构成

| 文件 | 内容 | 依赖 |
|---|---|---|
| `game.js` (2 MB) | 对战引擎：程序化背景、1v1 格斗、帧数据、技能、死灭洄游 | 纯 Canvas 2D |
| `huaiyu-story.js` (180 KB) | 怀玉篇剧情：地图库、对白、CG、分支、结局 | 注入 CSS + DOM |
| `toy.js` + `toy-sdk.js` | B 站小游戏 SDK | BiliJsBridge（App 注入） |

## 架构

```
game.js / huaiyu-story.js
        ↓ QuickJS
   JS↔C 绑定层
        ↓
  ┌─────────────┬──────────────┬─────────────┐
  │ Canvas2D    │ FakeDOM      │ BiliJsBridge│
  │ (SDL2)      │ (148 个 UI桩) │ (登录/排行)  │
  └─────────────┴──────────────┴─────────────┘
        ↓
   SDL2 输出 + 手柄输入
```

## 关键发现

- 主画布是 `#cv`，其余 148 个 `getElementById` 全部是 UI 面板（标题/设置/排行/暂停）
- 对战画面走 Canvas，DOM 只承载菜单 → 可用桩对象吸收 UI
- 登录走 `BiliJsBridge.postMessage`，方法名 `auth.login` / `auth.refreshUserInfo`
- 图形几乎全是程序化绘制（仅 4 个 `new Image`），不依赖大量素材

## 阶段

- [x] 阶段 1：QuickJS 交叉编译 + 运行时自检
- [ ] 阶段 2：Canvas 2D 实现（47 个 API）
- [ ] 阶段 3：FakeDOM + 事件
- [ ] 阶段 4：B 站扫码登录 + 排行榜
- [ ] 阶段 5：剧情模式（CSS 布局）

## 构建

CI 会下载 QuickJS 源码交叉编译，再链接本工程。本地需要 `DEVKITPRO` + `QUICKJS_DIR`。
