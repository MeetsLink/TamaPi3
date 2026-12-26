# TamaTown Tama-Go 公开硬件行为规格

本文依据芯片数据表、CPU 手册与公开硬件讲义整理。地址和操作数以十六进制书写，区间含两端，容量按 1024 进位。**已证实** 指文档明确描述的芯片功能，**设备观察** 来自讲者对整机的报告，**推导** 表示从上述数据计算得出。**待核实** 的项目需要单独记录采用的假设。

## 处理器和存储器

**已证实**　[Generalplus 数据表 v2.2 第 5 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/4273/5/GPLB52640A.html) 和 [第 9 页](https://www.alldatasheet.net/html-pdf/1146068/GENERALPLUS/GPLB51320A-NnnV-C/7760/9/GPLB51320A-NnnV-C.html)、[第 10 页](https://www.alldatasheet.net/html-pdf/1146068/GENERALPLUS/GPLB51320A-NnnV-C/8623/10/GPLB51320A-NnnV-C.html) 区分两款 8 位芯片。GPLB52640A 有 640 KiB 掩模 ROM，GPLB52320A 有 320 KiB。两款芯片均可驱动 64 × 32 个显示点。[整机规格汇编](https://tama.loociano.com/#tamatown-tama-go) 所列的型号与容量不相符。若输入为完整线性 ROM，建议根据 0xA0000 或 0x50000 字节区分两种容量。

| CPU 地址 | 行为 |
| --- | --- |
| 0000–05FF | 共 1536 字节 SRAM，包含声音单元使用的 0000–007F。图示中的 0600 按容量推导为右侧边界。 |
| 1000–1FFF | LCD 双口 RAM 所在窗口。实际显示存储只有 512 字节。 |
| 3000–3FFF | 内存映射外设寄存器所在窗口。 |
| 4000–7FFF、8000–BFFF | 分别访问选中 32 KiB 页的前半和后半。 |
| C000–FFFF | 始终访问第 0 页前 16 KiB，包含 SPU 表、保留区和向量。主程序分区由 CC00 开始。 |

**推导**　设 CPU 地址为 a，页号为 n。在可换页区，线性偏移为 `n × 0x8000 + a − 0x4000`。在固定区，偏移为 `a − 0xC000`。两种容量允许的 n 分别为 0–19 和 0–9（十进制）。例如大容量的第 19 页末字节偏移为 9FFFF。固定区不会随 n 改变。向量表 FFC0–FFEF 落在偏移 3FC0–3FEF。向量 FFFA–FFFD 按 6502 约定依次指向 NMI 和复位入口，对应偏移 3FFA 和 3FFC，取值低字节在前。CC00 只是分区边界，复位 PC 应按向量读取。

**待核实**　换页寄存器的地址、复位页号、无效页及未映射区的读值、窗口别名和 LCD 字节顺序。不要把整段 4 KiB 的 LCD 窗口当成独立物理内存。用户 IRQ 涉及独立槽位，不能只凭标准 6502 约定把所有 IRQ 指向 FFFE。

## CPU 行为范围

**设备观察**　[30C3 公开讲义第 15 页](https://fahrplan.events.ccc.de/congress/2013/Fahrplan/system/attachments/2195/original/30c3_%281%29.pdf#page=15) 将 GPLB5X 归入 6502 家族。芯片数据表未给出完整指令编码。

**参考基线**　[Sunplus CPU6502 手册 v2.1 第 7–22、23–58 页](https://www.manualslib.com/manual/1259150/Sunplus-Cpu6502.html) 与 [6502 指令参考](https://www.masswerk.at/6502/6502_instruction_set.html) 可用于建立初始模型。下面是通用语义，目标型号的差异须单独验证。

- A、X、Y、栈指针和状态均为 8 位。PC 和地址为 16 位，双字节操作数低位在前。零页寻址用 8 位索引回绕。条件跳转把有符号 8 位位移加到完整指令之后的 PC。
- 栈地址为 0100 加栈指针。压栈先写再减，出栈先加再读。JSR 压入下一条指令地址减一，先高后低。RTS 弹出该值再加一。硬件中断压入返回 PC 高字节、低字节、状态，随后屏蔽 IRQ。RTI 恢复状态和 PC，无额外加一。
- 状态从高到低为 N、V、保留、B、D、I、Z、C。标准 6502 的硬件中断状态副本中 B 为 0，PHP 和 BRK 的副本中 B 为 1。I 屏蔽可屏蔽中断。二进制 ADC 包含输入进位，SBC 减去操作数和 1−C，减法无借位时 C 为 1。比较只更新 N、Z、C。BIT 用按位与的结果更新 Z，并从操作数取 N 与 V。
- 标准 6502 条件分支通常耗时 2 周期，跳转成功加 1，成功且跨页再加 1。Sunplus 手册给出了多种内核和不同周期，且区分常规与厂商编码。标准时序只能作为初始近似。
- Sunplus 手册第 28–29、34–35、45–46、49 页列有对零页指定位的 CLR、INV、SET、TST。分别用于清零、翻转、置一、测试，TST 在所测位为零时置 Z。**待核实** 的是各操作码、实际支持的变体、修改指令对标志的影响、周期、十进制模式和间接跳转跨页细节。不能据此假设 GPLB52x 等同于某一款 65C02，或把未识别字节默认为空操作。

## 时基、功耗及中断

**已证实**　[数据表第 5 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/4273/5/GPLB52640A.html)、[第 9–10 页](https://www.alldatasheet.net/html-pdf/1146068/GENERALPLUS/GPLB51320A-NnnV-C/8623/10/GPLB51320A-NnnV-C.html) 和 [第 11 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/9409/11/GPLB52640A.html) 描述了两套时钟。

- 主振荡器可分频 2、4、8、16、32、64、128，16 MHz 振荡时 CPU 最高 8 MHz。实机主频和各分频选择值待核实。
- 独立 32,768 Hz 振荡器用于计时。两个 16 位定时计数器支持重装载。低频时基 TBL 可选 2、4、8、16 Hz，高频时基 TBH 可选 128、256、512 Hz 或标称 1 kHz。
- 向 3001 写 07 停止 CPU。若低速时钟仍开，可保留计时与 LCD 驱动，按键或计数器溢出等事件可唤醒。若低速时钟也关，则进入待机，RAM、I/O 状态保留。看门狗依赖低速时钟，启用后可能因一秒内未清除而复位。
- 数据表概述称有 9 个 IRQ 和 2 个 NMI。图中列出的 IRQ 来源包含两个时基、两个定时器、SPI、SPU 和 LCD 帧。低压检测及 Timer1 可触发 NMI。图未给出所有路由、屏蔽位、清除方法或优先级。

### IRQ 槽位

**文档顺序与地址推导**　[Generalplus AN0057，2008 年 11 月，第 3 页](https://datasheet.datasheetarchive.com/originals/library/Datasheet-076/DSAE0033787.pdf#page=3) 给出 GPLB5XXXXA 系列的 FFC0–FFDF 范围和 16 个顺序槽，保留项也占位。下表以首槽为十进制 0 号，按 `FFC0 + 2 × 槽号` 计算小端向量首地址。较新的 v2.2 数据表把整个用户向量区列为 FFC0–FFEF。两者重合的区域有上述槽位依据，FFE0–FFEF 的用途未确认。

| 事件 | 槽号（十进制） | 向量首地址 |
| --- | ---: | --- |
| Timer0 | 0 | FFC0 |
| 2048 时基 | 3 | FFC6 |
| 8192 时基 | 4 | FFC8 |
| SPU | 5 | FFCA |
| SPI | 6 | FFCC |
| LCD 帧 | 7 | FFCE |
| Timer1 | 10 | FFD4 |
| TBH | 12 | FFD8 |
| TBL | 13 | FFDA |

槽 1、2、8、9、11、14、15 在笔记中没有分配处理服务。上述编号来自厂商应用笔记。实际整机的中断使能位顺序、Timer1 选择 IRQ 或 NMI 的条件、不同芯片批次是否一致均待核实。槽号不能直接当作状态寄存器位号。

**设备观察**　[30C3 第 60 页](https://fahrplan.events.ccc.de/congress/2013/Fahrplan/system/attachments/2195/original/30c3_%281%29.pdf#page=60) 指出 Timer1 的中断推动主循环，LCD 刷新与 SPI 轮询也需要独立关注。建议以低速时钟和实际执行周期推进外设，CPU 暂停期间仍应处理可唤醒事件。

### 可定位的外设寄存器

**已证实**　[AN0057 第 1–2 页](https://datasheet.datasheetarchive.com/originals/library/Datasheet-076/DSAE0033787.pdf#page=1) 将下列地址与功能对应。按键唤醒示例使用 PA0 下拉输入，读取 PA 数据以锁存进入低功耗前的电平。示例仅说明芯片的能力，未指明 Tama-Go 的具体按键接线。

| 地址 | 文档说明的用途 |
| --- | --- |
| 3001 | CPU 时钟，写 07 停钟 |
| 3002 | 位 7 控制低速振荡器，清零关闭 |
| 3007 | 唤醒源配置，位 0 用于按键唤醒 |
| 3010、3011 | PA 配置、方向 |
| 3012、3013 | PA 数据、选通及上下拉配置 |
| 3040、3041 | LCD 工作参数，具体位域待核实 |
| 3042 | LCD 时钟，最低两位为 00 时选择低速振荡器 |
| 3049 | 位 7 控制 LCD 电荷泵，清零关闭 |

LCD 控制写入依赖 32 kHz 同步。厂商建议进入待机前先关电荷泵，至少等待 100 微秒，选取低速 LCD 时钟后再停低速振荡器。该等待量是硬件操作建议，不足以确定控制器内部延迟或帧率。

## 显示、声音与输入

**已证实**　[数据表第 7 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/5985/7/GPLB52640A.html) 和 [第 11 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/9409/11/GPLB52640A.html) 给出控制器能力。

- LCD 可用单色或四级灰度，最多 64 SEG × 32 COM。四灰度全屏需要 4096 位，恰好 512 字节。实际玻璃可视区、图标、方向、位平面和字节内顺序待核实。测试时可分别改变一个字节及一个位，保留原始 512 字节以区分写入错误和显示映射错误。
- SPU 支持 8 通道 PCM/ADPCM，具备可供软件使用的硬件乘法器。音频输出有 12 位 DAC 和 10 位 PWM。声道参数、乘法器地址及完成时序待核实。
- PA 为 8 位双向端口，可配置为唤醒输入。PB0、PB1 可接外部定时信号，PB3 可输出红外载波，PB4–PB7 在启用 SPI 后交给 SPI 控制器。SEG0–SEG15 可作键扫描输出。按键对应的端口位、上下拉、外置 EEPROM 连接和协议待核实。

**整机接口**　[Bandai 快速操作单](https://manuals.plus/m/a3d3256736d3d52c1ec7eca6353801f04e9d84f6b2cfcaf6490c914fed6868f3) 说明有 A、B、C 三个前置按键，常用作选择、确认、取消，背部另有复位键。操作单列出十个功能图标，提醒复位可能需要约 5 秒。输入层需能同时保持多个按键状态，才能传入 A+B 暂停或恢复、B+C 调节对比度等组合。模拟器应把这些输入送到端口，按键含义由运行中的程序处理。初次设置时按 B 应出现日期时间设置，A 改变数值，B 确认。以上可用作整机观察项。

## SPI 公仔

**已证实**　主机 SPI 的 PB4 为低有效片选，PB5 为时钟，PB6 为输出，PB7 为输入，见 [数据表第 7 页](https://www.alldatasheetit.com/html-pdf/1146061/GENERALPLUS/GPLB52640A/5985/7/GPLB52640A.html)。

**设备观察**　[30C3 第 21–23 页](https://fahrplan.events.ccc.de/congress/2013/Fahrplan/system/attachments/2195/original/30c3_%281%29.pdf#page=23) 报告了公仔连接器。接点 2 为时钟，3 为公仔输入，5 为供电，6 为片选，7 为公仔输出，1、4、8 用于地或跳线。带串行 ROM 的公仔与仅有跳线的简化附件需要分开考虑。公仔 ROM 属于外部 SPI 数据源，不应和主 CPU 固定区拼接。

**候选芯片协议**　讲者将具体的串行 ROM 型号列为推测。[GPR26L080A 数据表索引](https://www.alldatasheet.com/datasheet-pdf/pdf/1148020/GENERALPLUS/GPR26L080A.html) 明示该器件容量为 8 Mbit，即 1 MiB。下列事务适用于另一个候选型号 [GPR26L160A，数据表第 3、5–9 页](https://datasheet4u.com/pdf-down/G/P/R/GPR26L160A-Generalplus.pdf#page=8)，其容量为 16 Mbit，即 2 MiB。

1. 片选拉低开始一次新事务，片选拉高结束。SPI 支持模式 0、3，上升沿采入、下降沿移出，各字段均为高位先行。
2. 常速读先发一个 03 命令字节，接三字节地址，从 A23 到 A0。快速读改发 0B，地址之后还需时钟移入一个占位字节。地址的高三位不参与此型号的寻址。
3. 数据阶段从该地址起连续输出。每读完一个字节地址加一，1FFFFF 的下一字节回到 000000。例子为片选有效时输入 `03 1F FF FF`，其后两个读出字节依次来自末尾和开头。若片选提前拉高，下次选中需重新发送命令。

**待核实**　公仔实际型号、主机端 SPI 寄存器地址及完成标志、跳线编码、接入检测以及无附件时的电平。上述事务不能证明每款公仔都采用相同协议。
