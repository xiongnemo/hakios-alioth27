# Did you know?

Small things found out while porting, which explain what looks odd at first sight. 中文在后面。

## Why Notes on its side looks like an iPad's at one screen size, and like an iPhone's at another

iOS never asks how many pixels the screen has. It lays out by **points**, and by how wide the phone is in them:

| What the Redmi K40 tells iOS 27 | Pixels drawn | Points | On its side, iOS takes it for |
| --- | --- | --- | --- |
| the size of the iPhone 11 | 828 x 1792, twice a point | 414 x 896 | a large phone: "regular" width, so two columns, the list beside the note |
| the panel's own size | 1080 x 2400, three times a point | 360 x 800 | a small phone: "compact" width, one column |

A phone 414 points wide or more (iPhone XR, 11, the Plus and Max ones) gets the two columns on its side; 360 points is the
width of an iPhone mini, which does not. So the same 6.67" panel became a sharper picture *and* a smaller phone: letters and
icons are larger, and Notes shows one column.

And the numbers have a history: the iPhone 6 Plus to 8 Plus had 1080 pixels across as well, and drew 414 points at three
times, 1242 pixels, which the display then made 1.15 times smaller. The K40 could do exactly the same: 1242 x 2760 to
1080 x 2400 is 1.15 both ways. We tried the arithmetic, and stayed with the panel's own pixels: sharper, and a quarter less
to draw.

---

# 你知道吗？

移植时碰到的一些小知识，专门解释那些乍一看很奇怪的现象。

## 为什么备忘录横过来，有时像 iPad，有时像 iPhone？

iOS 排版从来不看屏幕有多少像素，看的是**点**，以及按点算这台手机有多宽：

| K40 告诉 iOS 27 的屏幕 | 实际画的像素 | 点数 | 横屏时 iOS 当它是 |
| --- | --- | --- | --- |
| iPhone 11 的尺寸 | 828 x 1792，一点两像素 | 414 x 896 | 大屏手机，宽度算「常规」，给两栏：左边列表，右边正文 |
| 屏幕自己的尺寸 | 1080 x 2400，一点三像素 | 360 x 800 | 小屏手机，宽度算「紧凑」，只有一栏 |

宽度到 414 点的机型（iPhone XR、11、各代 Plus 和 Max）横过来有两栏；360 点是 iPhone mini 的宽度，没有。所以同一块 6.67 寸的屏，换成原生分辨率以后画面更清楚了，在 iOS 眼里却变成了一台更小的手机：字和图标更大，备忘录横屏时只剩一栏。

这几个数字还有段历史：iPhone 6 Plus 到 8 Plus 的屏幕也是 1080 像素宽，但它们按 414 点、一点三像素去画，也就是 1242 像素，再由屏幕缩小到 1/1.15。K40 完全可以照做，1242 x 2760 缩到 1080 x 2400，两个方向正好都是 1.15。我们算过这笔账，最后还是选了屏幕自己的像素：更清楚，要画的也少四分之一。