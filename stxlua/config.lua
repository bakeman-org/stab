-- st 配置：~/.config/st/config.lua
-- 查找顺序：-C 参数 > $ST_CONFIG > $XDG_CONFIG_HOME/st/config.lua > ~/.config/st/config.lua
-- 只写要改的项，其余用 config.h 里编译进去的默认值。
-- 启动时读一次，改完退出重开。

return {
	-- ------------------------------------------------------------ 字体
	font = {
		family = "monospace",
		size = 32,
		-- 备用字体（emoji、符号字体），按顺序找
		fallback = { "NotoColorEmoji:pixelsize=10:antialias=true:autohint=true" },
		-- 想完全自己写 fontconfig 串时用这个，覆盖 family/size
		-- pattern = "monospace:pixelsize=32:antialias=true:autohint=true",
		width_scale = 1.0,
		height_scale = 1.0,
	},

	-- ------------------------------------------------------------ 窗口
	window = {
		padding = 2,
		-- 右侧可点击/拖拽的滚动条宽度（像素），0 关闭
		scrollbar_width = 12,
		cols = 80,
		rows = 24,
		alpha = 0.8,
		alpha_offset = 0.0,
		-- 绘制延迟区间（毫秒）：有更新到真正画之间的等待
		min_latency = 8,
		max_latency = 33,
	},

	-- ------------------------------------------------------------ 光标
	cursor = {
		shape = 2, -- 2 方块 4 下划线 6 竖线 7 雪人
		thickness = 2,
		blink = 800, -- 0 关闭闪烁
	},

	-- ------------------------------------------------------------ 屏幕
	screen = {
		alt = 1, -- 备用屏幕
		window_ops = 0, -- 非交互式窗口操作（OSC 52 写剪贴板）
		boxdraw = 1, -- 线条/方块字符用几何图形画
		boxdraw_bold = 0,
		boxdraw_braille = 0,
		tabspaces = 8,
		bell = 0, -- 响铃音量 -100..100，0 静音
		word_delimiters = " ",
	},

	-- ------------------------------------------------------------ shell
	shell = {
		command = "/bin/sh", -- -e 传入的命令优先，其次 scroll/utmp，再 SHELL
		term = "st-256color",
		stty = "stty raw pass8 nl -echo -iexten -cstopb 38400",
		vtiden = "\27[?6c",
		-- utmp = "/var/run/utmp",
		-- scroll = "scroll",
	},

	-- ------------------------------------------------------------ 鼠标
	mouse = {
		double_click = 300, -- 双击判定（毫秒）
		triple_click = 600, -- 三击判定（毫秒）
		fg = 7,
		bg = 0,
	},

	-- ------------------------------------------------------------ 颜色
	-- 严格对应 rexim/gruber-darker-theme.el 色表
	colors = {
		"#484848", -- 0  black        (gruber-darker-bg+3)
		"#c73c3f", -- 1  red          (gruber-darker-red-1)
		"#73c936", -- 2  green        (gruber-darker-green)
		"#ffdd33", -- 3  yellow       (gruber-darker-yellow)
		"#96a6c8", -- 4  blue         (gruber-darker-niagara)
		"#9e95c7", -- 5  magenta      (gruber-darker-wisteria)
		"#95a99f", -- 6  cyan         (gruber-darker-quartz)
		"#e4e4ef", -- 7  white        (gruber-darker-fg)
		"#565f73", -- 8  bright black (gruber-darker-niagara-1)
		"#f43841", -- 9  bright red   (gruber-darker-red)
		"#73c936", -- 10 bright green (gruber-darker-green)
		"#ffdd33", -- 11 bright yellow(gruber-darker-yellow)
		"#96a6c8", -- 12 bright blue  (gruber-darker-niagara)
		"#9e95c7", -- 13 bright magenta(gruber-darker-wisteria)
		"#95a99f", -- 14 bright cyan  (gruber-darker-quartz)
		"#f4f4ff", -- 15 bright white (gruber-darker-fg+1)

		cursor = "#ffdd33",
		reverse_cursor = "#282828",
		background = "#181818",
		foreground = "#e4e4ef",

		fg_index = 259, -- 默认前景
		bg_index = 258, -- 默认背景
		cursor_index = 256,
		rcursor_index = 257, -- 反色光标
		fill_index = 258, -- 清屏用的色
		attr_index = 11, -- 字体属性不符时的提示色
	},

	-- ------------------------------------------------------------ 按键
	-- 写法：{ "修饰键+键", "动作", 参数 }
	-- 修饰键：alt / ctrl / shift / super / mod1..mod5 / none / any，可用 + 叠加
	-- 键名用 X keysym：字母、数字、Return、Page_Up、0x1008FF13 之类
	--
	-- 内部动作：paste paste_primary copy zoom zoom_abs zoom_reset alpha
	--          num_lock scroll_up scroll_down send_break send_string
	--          print_screen print_selection toggle_printer
	--
	-- 外部脚本两种：
	--   exec = "命令"   后台跑，不喂输入，stdout 丢弃
	--   pipe = "命令"   把屏幕历史喂到脚本的 stdin
	--   find_toggle    开关内置查找栏（高亮 + 上一个/下一个）
	--
	-- 这里的绑定排在内置绑定之前，同键会覆盖 config.h 里的行为。
	keys = {
		-- 剪贴板
		{ "alt+v", "paste" },
		{ "alt+shift+v", "paste" },
		{ "alt+c", "copy" },
		{ "alt+shift+c", "copy" },
		{ "shift+insert", "paste" },

		-- 字号
		{ "alt+equal", "zoom", 1 },
		{ "alt+minus", "zoom", -1 },
		{ "alt+0", "zoom_reset" },

		-- 透明度
		{ "alt+a", "alpha", 0.05 },
		{ "alt+s", "alpha", -0.05 },

		-- 翻屏
		{ "alt+page_up", "scroll_up", -1 },
		{ "alt+page_down", "scroll_down", -1 },
		{ "alt+k", "scroll_up", 1 },
		{ "alt+j", "scroll_down", 1 },

		-- 复制整屏输出：st-copyout 从 stdin 读屏幕，必须 pipe
		{ "alt+i", pipe = "st-copyout" },

		-- URL 选择脚本 st-urlhandler 保留，但暂不绑按键（看不出它做了什么）

		-- 从屏幕历史里挑一个存在的路径复制 / 打开
		{ "alt+f", pipe = "st-filepath" },
		{ "alt+shift+f", pipe = "st-filepath -o" },

		-- VSCode 风格查找栏：输入即高亮，Enter 下一个，Shift+Enter 上一个，Esc 关闭
		{ "alt+g", "find_toggle" },
		-- 会话模式：只关闭当前 st 窗口，后台 daemon 继续运行
		{ "alt+shift+q", "session_close" },

		-- 往 pty 里塞一段字符串
		{ "alt+t", "send_string", "date\r" },
	},
}
