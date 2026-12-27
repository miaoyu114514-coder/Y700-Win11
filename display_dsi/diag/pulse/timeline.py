"""Build the self-contained HTML timeline from the paired record. No web access."""
from html import escape
import json
from replay import OUT, HZ, load, rel, window, PINS, require

LABELS = ["复位 RESET_N", "IO 使能", "正偏压 ENP", "负偏压 ENN", "背光使能"]
COLORS = {"low":"#b83c2c","high":"#027368","unknown":"#ac7011"}


def render(folder=OUT):
    raw,test,pulse,info=load(folder)
    report=json.loads((folder/"result.json").read_text(encoding="utf8"))
    require(report["pulse"]["sha256"]==pulse["sha256"] and report["os"]==info,"regenerate paired results")
    anchor=report["anchor"]
    markers=report["markers"]
    def point(event,link):
        hits=[m["ms"] for m in markers if m["event"]==event and m["link"]==link and m["ms"]>=0]
        require(len(hits)==1,event)
        return hits[0]
    def graph(lo,hi,step,marks):
        a,b=anchor+int(lo*HZ/1000),anchor+int(hi*HZ/1000)
        win=window(pulse,anchor,a,b)
        left=170
        def x(t):
            return left+890*(t-lo)/(hi-lo)
        def label(txt,xx,yy,size=13,align="start",color="#35455c"):
            return f'<text x="{xx:.2f}" y="{yy}" text-anchor="{align}" font-size="{size}" fill="{color}">{escape(txt)}</text>'
        s=['<svg viewBox="0 0 1095 356" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="引脚读数和显示事件时间轴">']
        for i,(number,name) in enumerate(zip(PINS,LABELS)):
            y=92+40*i
            s.append(label(name,8,y+4,14))
            s.append(label(str(number),153,y+4,13,"end","#64748b"))
            s.append(f'<rect x="{left}" y="{y-12}" width="890" height="24" rx="3" fill="#f0f4f7"/>')
        s.append(label("采样间隔",8,314,14))
        s.append(label("ms",153,314,13,"end"))
        scale=max(5,win["worst_bound_ms"])
        for t in range(lo,hi+1,step):
            xx=x(t)
            s.append(f'<path d="M{xx:.1f} 66V324" stroke="#dfe5eb" stroke-dasharray="3 5"/>')
            s.append(label(f"{t}",xx,346,12,"middle"))
        count=win["count"]
        height=50
        w=min(4,max(.75,535/count))
        paths={k:[] for k in COLORS}
        bars=[]
        for j in range(win["first_sample"],win["last_sample"]+1):
            q=pulse["ticks"][j]
            xx=x(rel(anchor,q))
            pins=pulse["edges"][pulse["index"][j]]["pins"]
            for i,item in enumerate(pins):
                y=92+40*i
                yy=y+{"high":-10,"low":2,"unknown":-4}[item["level"]]
                paths[item["level"]].append(f"M{xx:.2f},{yy}v8")
            gap=rel(pulse["ticks"][j-1],q+pulse["widths"][j]) if j>win["first_sample"] else 0
            graph_h=height*gap/scale
            if gap>0:
                color="#bb6330" if gap>=3 else "#8295ad"
                bars.append(f'<path d="M{xx:.2f},324v-{graph_h:.2f}" stroke="{color}" stroke-width="{w}"><title>{rel(anchor,q):.3f} ms · 间隔上界 {gap:.3f} ms</title></path>')
        for state,parts in paths.items():
            if parts:
                s.append(f'<path d="{"".join(parts)}" fill="none" stroke="{COLORS[state]}" stroke-width="{w}"/>')
        s.extend(bars)
        for t,title,row,alignment in marks:
            xx=x(t)
            color="#b43624" if "超时" in title else "#2457a1"
            y=20+row*26
            s.append(f'<path d="M{xx:.2f},{y+6}V268" stroke="{color}" stroke-width="1" stroke-dasharray="4 3" opacity=".9"/>')
            s.append(label(title,xx,y,14,alignment,color))
        s.append("</svg>")
        summary=f'{count:,} 组样本 · 最大间隔上界 {win["worst_bound_ms"]:.3f} ms'
        return '<div class="scroll">'+"".join(s)+'</div><div class="stats">'+summary+'</div>'

    snapshots=[point("setup_snapshot",i) for i in (0,1)]
    reads=[point("GET_POWER_MODE_result",i) for i in (0,1)]
    view1=graph(-10,50,5,[(0,"恢复开始",0,"middle"),(snapshots[0],"0 路快照",0,"middle"),
                           (snapshots[1],"1 路快照",1,"middle"),
                           (point("first_write",0),"首条写完成",0,"middle")])
    view2=graph(0,550,50,[(point("first_write",0),"首次写入",1,"middle"),
                           (point("DCS_0x29",0),"显示开启命令",0,"middle"),
                           (point("DSC_PPS",1),"两路 PPS 完成",1,"middle"),
                           (reads[0],"0 路读超时",0,"middle"),(reads[1],"1 路读超时",1,"middle")])
    view3=graph(-6420,-6300,20,[(-6395.543,"待机中段 · 数据缺口",0,"start")])
    section=""
    for label,key in [("唤醒前后各 5 秒","wide"),("恢复前 500 至后 700 ms","wake"),
                      ("恢复开始至首条写记录","begin_to_first_write"),("0 路快照至首条写记录","first_snapshot_to_first_write")]:
        c=report["windows"][key]
        def yn(item):
            return {True:"可排除",False:"无法排除",None:"窗口过短"}[item]
        section+=f'<tr><td>{label}</td><td>{c["count"]:,}</td><td>{c["worst_bound_ms"]:.3f} ms</td><td>{yn(c["excludes_11ms_low"])}</td><td>{yn(c["excludes_3ms_low"])}</td></tr>'
    html="""<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Y700 · 面板复位与 DSI 读回</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f2f5f8;color:#172a42;font:15px/1.68 "Segoe UI","Microsoft YaHei",sans-serif;font-variant-numeric:tabular-nums}
main{max-width:1160px;margin:auto;padding:36px 22px 48px}article{padding:24px 26px;background:white;border:1px solid #d8e0eb;border-radius:14px;margin:20px 0}
header{display:flex;gap:12px;flex-wrap:wrap;align-items:center;justify-content:space-between;color:#425472;font-weight:600}
header b{background:#d9eee8;color:#035b51;border-radius:6px;padding:3px 12px}h1{font-size:clamp(23px,3.2vw,32px);margin:18px 0 8px;line-height:1.4}
h2{font-size:18px;margin:0 0 10px}p{max-width:96ch;margin:8px 0;color:#42536b}.stats{color:#065d53;font-weight:600;text-align:right}
input{position:absolute;opacity:0}label{display:inline-block;padding:6px 14px;cursor:pointer;background:#ecf1f6;border-radius:6px;margin:8px 5px 12px 0;font-size:14px}
input:checked+label{background:#183b66;color:white}input:focus-visible+label{outline:3px solid #509dd6}.chart{display:none}
#a:checked~#init,#b:checked~#read,#c:checked~#gap{display:block}.scroll{overflow-x:auto}svg{width:100%;min-width:845px;display:block}
.legend,footer{font-size:13px;color:#536781}table{border-collapse:collapse;width:100%;min-width:650px}
td,th{border-bottom:1px solid #e4eaf1;text-align:right;padding:9px 10px}th{font-size:13px;color:#4b6078}th:first-child,td:first-child{text-align:left}
footer{padding:0 4px}strong{color:#15395e}@media(max-width:670px){main{padding:18px 12px}article{padding:16px 12px}label{padding:6px 8px}}
@media print{.chart{display:block;break-inside:avoid}label,input{display:none}svg{min-width:0}body{background:white}main{padding:0}}
</style><main>
<header><span>Y700 GEN 4　/　R4　/　2026-12-26　/　启动 12946</span><b>本轮已结束 · 桌面已恢复</b></header>
<h1>唤醒时未观察到原厂复位脉冲，两路读回均超时</h1>
<p>22,610 组 GPIO 读数中，五个控制脚都呈高电平。唤醒前后各 5 秒的采样密度足以排除持续 11 ms 的低电平。较短的脉冲仍可能落在采样空隙内。</p>
<article><h2>引脚读数与 DSI 命令</h2>
<div class="legend">时间单位为毫秒，零点为 WPP 恢复开始。绿色短线表示高电平读数，间隔图的橙色柱表示上界达到 3 ms。空白处没有实测值。</div>
<input type="radio" name="view" id="a" checked><label for="a">初始化前后</label>
<input type="radio" name="view" id="b"><label for="b">两路状态读回</label>
<input type="radio" name="view" id="c"><label for="c">待机采样缺口</label>
<div class="chart" id="init">@1@<p>0 路设置快照在 19.221 ms，首条写记录在 37.966 ms。此间 14 次观察均为高，最大间隔上界 2.113 ms。</p></div>
<div class="chart" id="read">@2@<p>两路压缩参数发送分别在 208.843 和 225.026 ms 返回成功。读取电源模式在 354.005 和 498.842 ms 返回状态 6，没有有效数据。竖线代表日志记录的时刻。</p></div>
<div class="chart" id="gap">@3@<p>最大不确定区间在唤醒约 6.4 秒前。它覆盖待机中段，不在面板恢复和命令发送窗口内。</p></div>
</article><article><h2>哪些低脉冲可以排除</h2><div class="scroll"><table><thead><tr><th>观察窗口</th><th>样本数</th><th>最大间隔上界</th><th>11 ms 低脉冲</th><th>3 ms 低脉冲</th></tr></thead>
<tbody>@rows@</tbody></table></div>
<p>按上一次采样开始到下一次采样结束计算，并包含窗口两端余量。结论仅适用于完整落在该窗口、能反映在 TLMM 输入位上的低脉冲。</p></article>
<footer>本轮没有测量 VDDIO、VSP 或 VSN 的实际电压，也没有直接读取中断寄存器。读命令等待失败无法单独证明面板损坏或中断丢失。</footer></main></html>"""
    require(report["os"]["boot"]==12946 and report["matches_screen_on_reference"] and
            report["pulse"]["count"]==22610 and [x["status"] for x in report["dsi"]["wake_reads"]]==[6,6],
            "this report is specific to the measured cycle")
    path=folder/"复位与读命令时间轴.html"
    path.write_text(html.replace("@1@",view1).replace("@2@",view2).replace("@3@",view3)
                    .replace("@rows@",section),encoding="utf8")
    return path


if __name__=="__main__":
    print(render())
