"""tracker.py [--tour RESULTS [--rate HZ] [--lines 720 or 1080]]: makes the progress page from tracker/*.json and the git log.

--tour reads the results of tools/play/tourplaces.sh into tracker/jobs.json first. The page goes to TRACKER_OUT of local.env,
or to out/progress.html. No story spoilers: jobs have only an episode and a number."""
import datetime, html, json, os, pathlib, re, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
EPISODES = [("Prologue", 0, 1), ("Episode 1", 1, 8), ("Episode 2", 9, 8), ("Episode 3", 17, 8), ("Episode 4", 25, 9),
            ("Episode 5", 34, 7), ("Epilogue", 41, 1), ("Minigames", 42, 26)]  # name, first job, number of jobs
FIRST_COMMIT = "2d18217"  # the last commit before this repository
PAUSE_MS = 100
STATES = {"none": ("Not measured yet", "\u2013"), "crash": ("Crashed in a test", "\u2715"), "slow": ("Below the target", "\u2193"), "pause": ("On target, with a short pause", "!"),
          "60": ("Steady 60 fps", "60"), "90": ("Steady 90 fps", "90"), "120": ("Steady 120 fps", "120"), "165": ("Steady 165 fps", "165")}


def read(name):
    path = ROOT / "tracker" / name
    return json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}


def read_tour(path, rate, lines):
    jobs, part = read("jobs.json"), {}
    date = datetime.date.fromtimestamp(os.path.getmtime(path)).isoformat()
    current = None
    for line in open(path, encoding="utf-8", errors="replace"):
        # The results of tools/play/minigames.sh have no "== job" lines.
        if (m := re.match(r"== job (\d+)", line)) or (m := re.match(r"place (\d+) start", line)) and m[1] != current:
            current = m[1]
            part = jobs[m[1]] = {"rate": rate, "lines": lines, "date": date, "places": 0, "late": 0, "worst": 0.0, "frames": 0, "loads": 0}
        if "exce\u00e7\u00e3o" in line and part:
            part["crash"] = True
        elif m := re.match(r"place .*: (\d+) frames, .* worst ([\d.]+) ms, (\d+) late, (\d+) at 30 fps(?: by the game, (\d+) loading screens, ([\d.]+) ms)?", line):
            part["places"] += 1
            part["frames"] += int(m[1])
            part["worst"] = max(part["worst"], float(m[6] or m[2]))  # without the frames of a loading screen
            part["late"] += int(m[3])
            part["loads"] += int(m[5] or 0)
    (ROOT / "tracker" / "jobs.json").write_text(json.dumps(dict(sorted(jobs.items(), key=lambda j: int(j[0]))), indent=1) + "\n", encoding="utf-8")


def state(job):
    if not job or not job["places"]:
        return "none"
    if job.get("crash"):
        return "crash"
    if job["late"] > 0.02 * job["frames"]:
        return "slow"
    return "pause" if job["worst"] > PAUSE_MS else str(job["rate"])


def local(name, default):
    env = ROOT / "local.env"
    m = re.search(rf'^{name}="?([^"\n]*)"?$', env.read_text(encoding="utf-8"), re.M) if env.exists() else None
    return m[1].strip() if m else default


def commits():
    out = subprocess.run(["git", "log", "--first-parent", "--format=%ad\t%s", "--date=format:%d %b %H:%M", f"{FIRST_COMMIT}..HEAD"],
                         cwd=ROOT, capture_output=True, text=True, encoding="utf-8").stdout.splitlines()
    return [c.split("\t", 1) for c in out]


e = html.escape
TICK, RING, PLAY = "\u2713", "\u25cb", "\u25b6"


def meter(done, total):
    return f'<div class="meter" role="img" aria-label="{done} of {total} steps"><i style="width:{100 * done / total:.0f}%"></i></div>'


def bullet(speed):
    top, fps = 140, speed["fps"]
    marks = "".join(f'<span class="mark" style="left:{100 * v / top:.1f}%"><b>{v}</b> {t}</span>' for v, t in ((60, "first"), (90, "then"), (120, "then")))
    return f'<div class="bullet" data-tip="{fps} fps now. Steps: 60, 90, 120"><i style="width:{100 * fps / top:.1f}%"></i>{marks}</div>'


def frame_chart(frame):
    top = 18
    rows = "".join(f'<div class="row" tabindex="0" data-tip="{e(p["name"])}: {p["ms"]} ms. {e(p["note"])}"><span class="name">{e(p["name"])}</span>'
                   f'<span class="plot"><i style="width:{100 * p["ms"] / top:.1f}%"></i><em style="left:{100 * p["ms"] / top:.1f}%">{p["ms"]}</em></span></div>'
                   for p in frame["parts"])
    lines = "".join(f'<span class="line" style="left:{100 * ms / top:.2f}%"><b>{t}</b></span>' for ms, t in ((8.33, "120 fps: 8.3"), (11.11, "90 fps: 11.1"), (16.67, "60 fps: 16.7")))
    return f'<div class="chart"><div class="lines"><span class="name"></span><span class="plot">{lines}</span></div>{rows}</div>'


def job_grid(jobs):
    out = []
    for name, first, count in EPISODES:
        cells = []
        for i in range(count):
            job = jobs.get(str(first + i))
            s = state(job)
            label = f"{name}, job {i + 1}" if count > 1 else name
            detail = f"{STATES[s][0]} at {job['lines']}p. {job['places']} places, longest frame {job['worst']:.0f} ms, {job['late']} late frames, {job['date']}" if job else STATES[s][0]
            cells.append(f'<span class="cell s{s}" tabindex="0" aria-label="{e(label)}: {e(detail)}" data-tip="{e(label)}: {e(detail)}">{STATES[s][1]}</span>')
        out.append(f'<div class="episode"><span class="name">{name}</span><span class="cells">{"".join(cells)}</span></div>')
    used = [s for s in STATES if s in {"none", "pause", "60", "90"} or any(state(j) == s for j in jobs.values())]
    legend = "".join(f'<span><span class="cell small s{s}">{STATES[s][1]}</span>{STATES[s][0]}</span>' for s in used)
    return "".join(out) + f'<div class="legend">{legend}</div>'


def milestones(items):
    out, current = [], next((i for i, m in enumerate(items) if not all(d for _, d in m["steps"])), None)
    for i, m in enumerate(items):
        done, total = sum(d for _, d in m["steps"]), len(m["steps"])
        kind, word = ("done", f"{TICK} Done") if done == total else ("now", f"{PLAY} Now") if i == current else ("next", "Started" if done else "Later")
        steps = "".join(f'<li class="{"ok" if d else ""}">{TICK if d else RING} {e(t)}</li>' for t, d in m["steps"])
        out.append(f'<details class="ms {kind}"{" open" if kind == "now" else ""}><summary><span class="no">{i + 1}</span><span class="t"><b>{e(m["name"])}</b>'
                   f'<small>{e(m["goal"])}</small></span>{meter(done, total)}<span class="count">{done}/{total}</span><span class="tag">{word}</span></summary><ul>{steps}</ul></details>')
    return "".join(out)


def table(head, rows):
    return ("<table><tr>" + "".join(f"<th>{e(h)}</th>" for h in head) + "</tr>"
            + "".join("<tr>" + "".join(f"<td>{e(str(c))}</td>" for c in r) + "</tr>" for r in rows) + "</table>")


def page():
    p, jobs, log = read("progress.json"), read("jobs.json"), commits()
    states = [state(jobs.get(str(j))) for j in range(42)]
    steady = lambda fps: f'{sum(s.isdigit() and int(s) >= fps for s in states)} of 42'
    done = sum(all(d for _, d in m["steps"]) for m in p["milestones"])
    now = datetime.datetime.now().strftime("%d %b %Y, %H:%M")
    job_rows = [(f"{n}, job {i + 1}" if c > 1 else n, STATES[state(jobs.get(str(f + i)))][0], *(
        (f'{j["lines"]}p', j["worst"], j["late"], j["places"], j["date"]) if (j := jobs.get(str(f + i))) else ("", "", "", "", ""))) for n, f, c in EPISODES for i in range(c)]
    tile = lambda label, value, note: f'<div class="card tile"><small>{label}</small><strong>{value}</strong><span>{note}</span></div>'
    return TEMPLATE.format(
        updated=now, now=e(p["now"]), fps=p["speed"]["fps"], where=e(p["speed"]["where"]), note=e(p["speed"]["note"]), date=p["speed"]["date"],
        bullet=bullet(p["speed"]),
        tiles=tile("First goal: jobs at a steady 60 fps", steady(60), f"{states.count('none')} not measured yet, {states.count('pause')} with a short pause. {sum(j['lines'] == 1080 for n, j in jobs.items() if int(n) < 42)} measured at 1080p")
        + tile("Second goal: jobs at a steady 90 fps", steady(90), f"Third goal, 120 fps: {steady(120)}")
        + tile("Milestones done", f"{done} of {len(p['milestones'])}", f"{len(log)} commits in the new repository"),
        milestones=milestones(p["milestones"]), grid=job_grid(jobs), chart=frame_chart(p["frame"]), chart_where=e(p["frame"]["where"]),
        log="".join(f"<li><time>{d[8:]}.{d[5:7]}.</time><span>{e(t)}</span></li>" for d, t in p["log"][:8]),
        commits="".join(f"<li><time>{e(d)}</time><span>{e(t)}</span></li>" for d, t in log[:12]) or "<li>None yet</li>",
        job_table=table(("Job", "State", "Picture", "Longest frame, ms", "Late frames", "Places", "Date"), job_rows),
        frame_table=table(("Part", "ms", "Note"), [(x["name"], x["ms"], x["note"]) for x in p["frame"]["parts"]]
                          + [("Limit at 60 fps", 16.7, ""), ("Limit at 90 fps", 11.1, ""), ("Limit at 120 fps", 8.3, "")]))


TEMPLATE = """<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Sly 4 PC port: progress</title>
<style>
:root{{color-scheme:light;--page:#f9f9f9;--card:#fff;--ink:#191919;--soft:#666;--grid:#e7e7e7;--axis:#c2c2c2;--blue:#257de0;--deep:#0b4596;--wash:#cce3fd;--good:#0aac23;--goodtext:#006c10;--warn:#fbb315;--bad:#dc3c3d;--ring:rgba(11,11,11,.1)}}
@media(prefers-color-scheme:dark){{:root{{color-scheme:dark;--page:#0b0b0b;--card:#191919;--ink:#efefef;--soft:#9c9c9c;--grid:#303030;--axis:#474747;--blue:#338ced;--deep:#1a5cb8;--wash:#0e3d7e;--goodtext:#53c556;--ring:rgba(255,255,255,.1)}}}}
*{{box-sizing:border-box;margin:0}}
body{{font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif;background:var(--page);color:var(--ink);padding:28px 20px 60px}}
main{{max-width:1080px;margin:auto;display:grid;gap:16px}}
h1{{font-size:24px}} h2{{font-size:16px;margin-bottom:12px}} small,.soft{{color:var(--soft);font-size:13px}}
header{{display:flex;justify-content:space-between;align-items:end;flex-wrap:wrap;gap:8px}}
.card{{background:var(--card);border:1px solid var(--ring);border-radius:12px;padding:18px 20px}}
.now{{border-left:4px solid var(--blue)}}
.top{{display:grid;grid-template-columns:1.5fr 1fr;gap:16px}} .tiles{{display:grid;gap:16px}} .two{{display:grid;grid-template-columns:1fr 1fr;gap:16px}}
.hero strong{{font-size:60px;line-height:1.1;font-weight:650}} .hero strong span{{font-size:22px;font-weight:500;color:var(--soft)}}
.tile{{padding:12px 18px;display:grid;grid-template-columns:1fr auto;align-items:center}} .tile strong{{font-size:24px;grid-row:span 2;grid-column:2;grid-row-start:1}} .tile span{{color:var(--soft);font-size:13px}}
.bullet{{position:relative;height:14px;background:var(--wash);border-radius:4px;margin:16px 0 34px}} .bullet>i{{position:absolute;inset:0 auto 0 0;background:var(--blue);border-radius:0 4px 4px 0}}
.mark{{position:absolute;top:-4px;height:22px;border-left:1.5px dashed var(--soft);font-size:13px;color:var(--soft);white-space:nowrap;padding:22px 0 0 0;transform:translateX(-1px)}} .mark b{{color:var(--ink)}}
.meter{{width:110px;height:8px;border-radius:4px;background:var(--wash);overflow:hidden}} .meter i{{display:block;height:100%;background:var(--blue);border-radius:4px}} .done .meter i{{background:var(--good)}}
.ms{{border-top:1px solid var(--grid)}} .ms:first-of-type{{border-top:0}} summary{{cursor:pointer}} .ms summary{{display:grid;grid-template-columns:26px 1fr 110px 34px 74px;gap:12px;align-items:center;padding:9px 0;list-style:none}}
.ms summary::-webkit-details-marker{{display:none}} .no{{color:var(--soft);text-align:right}} .t small{{display:block}} .count{{font-variant-numeric:tabular-nums;color:var(--soft);font-size:13px}} .tag{{font-size:13px;color:var(--soft)}}
.now .tag{{color:var(--ink);font-weight:600}} .done .tag{{color:var(--goodtext);font-weight:600}} .ms ul{{list-style:none;padding:0 0 12px 38px;color:var(--soft);font-size:14px}} .ms li.ok{{color:var(--ink)}}
.ms.now{{border-left:0}}
.episode{{display:flex;align-items:center;gap:12px;margin:6px 0}} .episode .name{{width:80px;color:var(--soft);font-size:13px}} .cells{{display:flex;gap:4px;flex-wrap:wrap}}
.cell{{display:inline-grid;place-items:center;width:42px;height:32px;border-radius:5px;font-size:13px;font-weight:600;background:var(--grid);color:var(--soft)}} .cell.small{{width:30px;height:20px;font-size:11px;margin-right:6px}}
.s60{{background:var(--blue);color:#fff}} .s90{{background:var(--deep);color:#fff}} .s120,.s165{{background:var(--good);color:#fff}} .spause{{background:var(--warn);color:#0b0b0b}} .sslow,.scrash{{background:var(--bad);color:#fff}}
.legend{{display:flex;flex-wrap:wrap;gap:6px 18px;margin-top:14px;font-size:13px;color:var(--soft)}} .legend>span{{display:flex;align-items:center}}
.chart{{position:relative;padding-top:24px}} .row,.lines{{display:grid;grid-template-columns:220px 1fr;align-items:center}} .row{{height:34px}} .row .name{{font-size:14px}} .plot{{position:relative;height:18px}}
.row .plot i{{position:absolute;inset:0 auto 0 0;background:var(--blue);border-radius:0 4px 4px 0}} .row em{{position:absolute;font-style:normal;font-size:13px;padding-left:8px;line-height:18px;background:var(--card);z-index:2}}
.lines{{position:absolute;inset:0;pointer-events:none}} .lines .plot{{height:100%}} .line{{position:absolute;top:20px;bottom:0;border-left:1.5px dashed var(--soft)}} .line b{{position:absolute;top:-20px;font-size:12px;font-weight:500;color:var(--soft);white-space:nowrap;transform:translateX(-50%)}}
.row:hover i,.cell:hover{{filter:brightness(1.12)}} :focus-visible{{outline:2px solid var(--blue);outline-offset:2px}}
.list{{list-style:none;padding:0;font-size:14px}} .list li{{display:grid;grid-template-columns:92px 1fr;gap:8px;padding:5px 0;border-top:1px solid var(--grid)}} .list li:first-child{{border:0}} time{{color:var(--soft);font-size:13px;font-variant-numeric:tabular-nums}} .log li{{grid-template-columns:52px 1fr}}
table{{border-collapse:collapse;font-size:13px;margin-top:10px;width:100%}} td,th{{text-align:left;padding:4px 10px 4px 0;border-top:1px solid var(--grid);font-variant-numeric:tabular-nums}} .data{{margin-top:14px}} .data summary{{color:var(--soft);font-size:13px}}
#tip{{position:fixed;display:none;max-width:320px;background:var(--ink);color:var(--card);font-size:13px;padding:7px 10px;border-radius:6px;pointer-events:none;z-index:9}}
@media(max-width:820px){{.top,.two{{grid-template-columns:1fr}} .ms summary{{grid-template-columns:22px 1fr 34px 70px}} .ms .meter{{display:none}} .row,.lines{{grid-template-columns:130px 1fr}}}}
</style></head><body><main>
<header><div><h1>Sly Cooper: Thieves in Time, PC port</h1><span class="soft">Goal: the whole game at 1080p, first with 60 fps, then 90, then 120, then more. No story spoilers on this page.</span></div><span class="soft">Updated {updated}</span></header>
<div class="card now"><b>Now:</b> {now}</div>
<section class="top"><div class="card hero"><small>Speed in a heavy scene, without a cap</small><br><strong>{fps} <span>fps</span></strong>{bullet}<span class="soft">{where}, {date}. {note}</span></div><div class="tiles">{tiles}</div></section>
<section class="card"><h2>Milestones</h2>{milestones}</section>
<section class="card"><h2>Speed in the 42 jobs of the story and in the minigames</h2>{grid}<details class="data"><summary>Show as a table</summary>{job_table}</details></section>
<section class="card"><h2>Where one frame spends its time, in milliseconds</h2><p class="soft">{chart_where}. The parts run side by side, so they do not add up. Every bar must end left of a line to reach that speed.</p>{chart}<details class="data"><summary>Show as a table</summary>{frame_table}</details></section>
<section class="two"><div class="card"><h2>What happened</h2><ul class="list log">{log}</ul></div><div class="card"><h2>Latest commits</h2><ul class="list">{commits}</ul></div></section>
</main><div id="tip"></div><script>
const tip=document.getElementById('tip');
function show(t,x,y){{tip.textContent=t.dataset.tip;tip.style.display='block';const r=tip.getBoundingClientRect();tip.style.left=Math.min(x+12,innerWidth-r.width-8)+'px';tip.style.top=(y+18+r.height>innerHeight?y-r.height-10:y+18)+'px'}}
document.addEventListener('mousemove',v=>{{const t=v.target.closest('[data-tip]');t?show(t,v.clientX,v.clientY):tip.style.display='none'}});
document.addEventListener('focusin',v=>{{const t=v.target.closest('[data-tip]');if(t){{const r=t.getBoundingClientRect();show(t,r.left,r.bottom-10)}}}});
document.addEventListener('focusout',()=>tip.style.display='none');
setTimeout(()=>location.reload(),120000);
</script></body></html>
"""

if __name__ == "__main__":
    if "--tour" in sys.argv:
        option = lambda name, default: sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
        read_tour(option("--tour", ""), int(option("--rate", 60)), int(option("--lines", 1080)))
    out = pathlib.Path(local("TRACKER_OUT", str(ROOT / "out" / "progress.html")))
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(page(), encoding="utf-8")
    print("wrote", out)
