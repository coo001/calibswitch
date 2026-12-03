#!/usr/bin/env python3
"""Render recorded CalibSwitch guest evidence using only the Python standard library."""

import argparse
from dataclasses import dataclass, field
from decimal import Decimal
from html import escape
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
MODES = {
    "baseline": "Two sequential files",
    "tmprename": "Temp file + rename",
    "shmmutex": "Default mutex",
    "shmrobust": "Robust mutex",
    "seqlock": "seqlock",
    "calibswitch": "CalibSwitch",
}
ALT_LOG = "g4_alt_qemu_x86_64_20261202_run1.log"
MUTEX_LOG = "g4_alt_qemu_x86_64_20261202_run2_mutex.log"
KILL_LOG = "g4_killbench_1000x100_seed20261202.log"
RESTART_LOG = "killbench_v2_qemu_20261203.log"
OPERATOR_LOG = "operator_v2_qemu_20261203.log"
PAIR = r"yaw_mdeg=(-?\d+) toff_us=(-?\d+)"
GEN_PAIR = r"gen=(\d+) " + PAIR


@dataclass(frozen=True)
class LogLine:
    source: str
    number: int
    value: str

    @property
    def detail(self):
        return f"{self.source}:{self.number} · {self.value}"


def read_log(path):
    lines = path.read_text(encoding="utf-8").splitlines()
    if not any(line.strip() for line in lines):
        raise ValueError(f"{path.name}: empty log")
    return [LogLine(path.name, number, value.rstrip()) for number, value in enumerate(lines, 1)]


def fields(line):
    return dict(re.findall(r"(\S+?)=([^\s;]+)", line.value))


def matches(lines, pattern):
    for line in lines:
        match = re.search(pattern, line.value)
        if match:
            yield line, match


def one(lines, pattern):
    found = list(matches(lines, pattern))
    if len(found) != 1:
        raise ValueError(f"{lines[0].source}: expected one match for {pattern!r}, found {len(found)}")
    return found[0]


@dataclass
class ControlRun:
    samples: list = field(default_factory=list)
    result: LogLine = None
    error: LogLine = None
    stale: LogLine = None

    @property
    def stats(self):
        return fields(self.result)


def control_runs(path):
    runs = {}
    case = None
    for line in read_log(path):
        heading = re.match(r"---- (\w+) ([NK]):", line.value)
        if heading:
            case = heading.groups()
            if case in runs:
                raise ValueError(line.detail)
            runs[case] = ControlRun()
        elif case is None:
            continue
        elif line.value.startswith("[ctrlloop] tick "):
            match = re.match(r"\[ctrlloop\] tick (\d+): MIXED pair yaw from gen (\d+).*"
                             r"\+ toff from gen (\d+)", line.value)
            if match is None:
                raise ValueError(line.detail)
            runs[case].samples.append((*map(int, match.groups()), line))
        elif line.value.startswith("[ctrlloop] RESULT mode="):
            runs[case].result = line
            if fields(line)["mode"] != case[0]:
                raise ValueError(line.detail)
        elif line.value.startswith("[ctrlloop] RESULT heading_error"):
            runs[case].error = line
        elif line.value.startswith("[ctrlloop] RESULT stale_ticks="):
            runs[case].stale = line
    for run in runs.values():
        if any(line is None for line in (run.result, run.error, run.stale)):
            raise ValueError(f"{path.name}: incomplete control-loop run")
        stats = run.stats
        total = int(stats["mixed_ticks"])
        first, last = (int(stats[key]) for key in ("first_mixed_tick", "last_mixed_tick"))
        if total:
            valid = (0 <= first <= last < int(stats["ticks"])
                     and len(run.samples) <= total
                     and all(first <= tick <= last for tick, *_ in run.samples))
        else:
            valid = not run.samples and first == last == -1
        if not valid:
            raise ValueError(run.result.detail)
    return runs


def gen_color(generation):
    return f"hsl({(generation * 137 + 68) % 360},67%,44%)"


def label(x, y, value, css="note", anchor="start"):
    return (f'<text x="{x}" y="{y}" class="{css}" text-anchor="{anchor}">'
            f'{escape(str(value))}</text>')


def line(x1, y1, x2, y2, css="rule"):
    return f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" class="{css}"/>'


def marker(x, y, generation, detail, second=None, mixed=False):
    title = f"<title>{escape(detail)}</title>"
    color = gen_color(generation) if generation is not None else "#64748b"
    if mixed:
        shape = (f'<path d="M-7 0 0 -7 0 7Z" fill="{color}"/>'
                 f'<path d="M0 -7 7 0 0 7Z" fill="{gen_color(second) if second is not None else color}"/>'
                 '<path d="M-7 0 0 -7 7 0 0 7Z" class="outline"/>')
    elif generation is None:
        shape = '<rect x="-5" y="-5" width="10" height="10" rx="2" fill="#64748b"/>'
    else:
        shape = f'<circle r="6" fill="{color}" stroke="#fff" stroke-width="1.4"/>'
    return f'<g transform="translate({x} {y})">{title}{shape}</g>'


def control_timeline(runs):
    parts = [
        label(28, 42, "CalibSwitch guest evidence", "title"),
        label(28, 68, "QNX 8.0 · x86-64 · QEMU TCG · synthetic camera–IMU calibration"),
        label(28, 107, "Mixed calibration reads by control-loop tick", "heading"),
        label(28, 130, "Split diamond = logged yaw and time-offset generations (left / right). Gray diamond = mixed endpoint."),
        label(28, 149, "The log records early mixed-run starts and the first/last mixed tick. Blank spans have no per-tick detail."),
        label(866, 174, "Mixed / ticks", "column"),
        label(977, 174, "Last gen", "column"),
    ]
    for group_y, case, name in ((183, "N", "Normal updates"),
                                (345, "K", "Writer killed mid-update, then restarted")):
        parts.append(label(28, group_y + 18, name, "column"))
        for row, mode in enumerate(("baseline", "tmprename", "calibswitch")):
            y = group_y + 52 + 38 * row
            run = runs[mode, case]
            stats = run.stats
            ticks = int(stats["ticks"])

            def tick_x(tick):
                return round(238 + 604 * tick / (ticks - 1), 2)

            parts.extend((label(28, y + 4, MODES[mode]), line(238, y, 842, y),
                          label(238, y + 16, "0", "axis"),
                          label(842, y + 16, ticks - 1, "axis", "end"),
                          label(866, y + 4, f'{stats["mixed_ticks"]} / {ticks}')))
            generation = int(stats["last_gen"])
            parts.extend((marker(982, y, generation, run.result.detail),
                          label(994, y + 4, generation)))
            markers = {tick: (yaw, toff, record.detail)
                       for tick, yaw, toff, record in run.samples}
            for key in ("first_mixed_tick", "last_mixed_tick"):
                tick = int(stats[key])
                if tick >= 0:
                    markers.setdefault(tick, (None, None, f"Tick {tick} · {run.result.detail}"))
            if markers:
                for tick in sorted({min(markers), max(markers)} - {0, ticks - 1}):
                    parts.append(label(tick_x(tick), y + 16, tick, "axis", "middle"))
            for index, (tick, (yaw, toff, detail)) in enumerate(sorted(markers.items())):
                x = tick_x(tick)
                head_y = y - 6 - index % 3 * 10
                parts.extend((line(x, y, x, head_y, "stem"),
                              marker(x, head_y, yaw, detail, second=toff, mixed=True)))
    return parts


def snapshot_timeline(lines, y):
    points = []
    events = (
        (r"\[hold: fd opened earlier, first read\] " + GEN_PAIR, "Open held fd"),
        (r"discarded uncommitted stage .* current stays gen=(\d+)", "Stage dropped"),
        (r"\[calibswitchd\] commit: now " + GEN_PAIR, "Commit"),
        (r"\[hold: same fd after others committed\] " + GEN_PAIR, "Read held fd"),
        (r"\[hold: fresh open\] " + GEN_PAIR, "Read fresh fd"),
        (r"commit refused: staged on gen=\d+ but current is gen=(\d+)", "Stale commit refused"),
    )
    for pattern, name in events:
        points.extend((record, int(match[1]), name) for record, match in matches(lines, pattern))
    points.sort(key=lambda item: item[0].number)
    parts = [line(58, y, 982, y)]
    for index, (record, generation, name) in enumerate(points):
        x = round(66 + index * 908 / max(len(points) - 1, 1), 2)
        parts.extend((marker(x, y, generation, record.detail),
                      label(x, y - 12, f"Gen {generation}", "column", "middle"),
                      label(x, y + 22, name, "axis", "middle")))
    return parts


def demo_timeline(lines, top):
    stages = {int(match[1]): record.number
              for record, match in matches(lines, r"^---- (\d+)\.")}
    range_line, range_refused = one(lines, r"^stage\s+refused: ERANGE .* current stays gen=(\d+)")
    stale_line, stale = one(lines, r"^commit\s+refused: EAGAIN, .* current is gen=(\d+)")
    kill_section = lines[stages[5] - 1:stages[6] - 1]
    dropped_line, dropped = one(kill_section, r"^\[calibswitchd\] close: discarded .* current stays gen=(\d+)")
    rename_stale, _ = one(lines[stages[4] - 1:stages[5] - 1], r"file now: " + PAIR)
    rename_kill, _ = one(kill_section, r"file now: " + PAIR)
    temp_file, _ = one(kill_section, r"left behind: (\S+)")
    parts = [
        label(28, top, "Operator demo", "heading"),
        label(28, top + 21, "Scenario order · rename records pair values without generation IDs."),
    ]
    for x, name in ((292, "Range check"), (546, "Stale writer"), (800, "Writer killed before commit")):
        parts.append(label(x, top + 56, name, "column"))
    for y, name in ((top + 85, "CalibSwitch"), (top + 117, "Temp file + rename")):
        parts.extend((label(28, y + 4, name, "column"), line(262, y + 15, 1012, y + 15)))
    cells = (
        (292, top + 85, "ERANGE · gen " + range_refused[1], int(range_refused[1]), range_line.detail),
        (546, top + 85, "EAGAIN · gen " + stale[1], int(stale[1]), stale_line.detail),
        (800, top + 85, "Stage dropped · gen " + dropped[1], int(dropped[1]), dropped_line.detail),
        (546, top + 117, "Writer B overwrites A", None, rename_stale.detail),
        (800, top + 117, "Pair retained · temp file left", None, f"{rename_kill.detail} / {temp_file.detail}"),
    )
    for x, y, name, generation, detail in cells:
        parts.extend((marker(x, y, generation, detail), label(x + 12, y + 4, name)))
    parts.append(label(304, top + 121, "No demo record", "axis"))

    watch = [(record, Decimal(match[1]), int(match[2]))
             for record, match in matches(lines, r"^watch\s+t=\s*(\d+\.\d+) ms " + GEN_PAIR)]
    if not watch or watch[-1][1] <= 0:
        raise ValueError(f"{lines[0].source}: missing watcher observations")
    y = top + 195
    parts.extend((label(28, y + 4, "ionotify watcher · elapsed ms", "column"),
                  line(238, y, 986, y)))
    last_ms = watch[-1][1]
    for record, elapsed, generation in watch:
        x = round(238 + 748 * float(elapsed / last_ms), 2)
        anchor = "end" if elapsed == last_ms else "start" if elapsed == watch[0][1] else "middle"
        parts.extend((marker(x, y, generation, record.detail),
                      label(x, y - 12, f"Gen {generation}", "column", anchor),
                      label(x, y + 21, elapsed, "axis", anchor)))
    return parts


def timeline(runs, minimal, demo):
    height = 688 + (280 if demo else 0)
    parts = control_timeline(runs)
    parts.extend((line(28, 510, 1012, 510),
                  label(28, 544, "Per-open snapshot proof", "heading"),
                  label(28, 566, "Event order · each generation keeps its color across the recorded reads and commits.")))
    parts.extend(snapshot_timeline(minimal, 620))
    if demo:
        parts.append(line(28, 674, 1012, 674))
        parts.extend(demo_timeline(demo, 714))
    parts.append(label(28, height - 12, "Hover over a marker for its captured log line.", "axis"))
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="1040" height="{height}" '
        f'viewBox="0 0 1040 {height}" role="img" aria-labelledby="timeline-title timeline-desc">\n'
        '<title id="timeline-title">CalibSwitch guest timelines</title>\n'
        '<desc id="timeline-desc">Control-loop mixed ticks for two sequential files, temp file '
        'plus rename, and CalibSwitch. The snapshot proof follows a held and a freshly opened '
        'file descriptor.</desc>\n'
        '<style>text{font:13px system-ui,sans-serif;fill:#172b40}'
        '.title{font-size:30px;font-weight:720}.heading{font-size:19px;font-weight:700}'
        '.column{font-weight:650}.axis{font-size:11px;fill:#465c71}'
        '.rule{stroke:#cdd9e5}.stem{stroke:#9d3d29}.outline{stroke:#9d3d29;fill:none}</style>\n'
        f'<rect width="1040" height="{height}" rx="16" fill="#f5f8fc"/>\n'
        + "\n".join(parts) + "\n</svg>\n"
    )


@dataclass
class Table:
    title: str
    headers: tuple
    rows: list
    source: str

    def markdown(self):
        def row(values):
            return "| " + " | ".join(str(value).replace("|", r"\|") for value in values) + " |"
        return "\n".join([f"## {self.title}", "", row(self.headers),
                          row(["---"] * len(self.headers)), *map(row, self.rows),
                          "", self.source, ""])

    def html(self):
        head = "".join(f'<th scope="col">{escape(value)}</th>' for value in self.headers)
        body = []
        for first, *cells in self.rows:
            body.append(f'<tr><th scope="row">{escape(str(first))}</th>'
                        + "".join(f"<td>{escape(str(value))}</td>" for value in cells) + "</tr>")
        return (f'<div class="scroll"><table><caption>{escape(self.title)}</caption>'
                f"<thead><tr>{head}</tr></thead><tbody>{''.join(body)}</tbody></table></div>"
                f"<p>{escape(self.source)}</p>")


def result_tables(runs, kill, minimal, checks, restarts, operator):
    comparison = []
    for mode, name in MODES.items():
        normal, killed = (runs[mode, case] for case in "NK")
        n, k = normal.stats, killed.stats
        error, stale = fields(killed.error), fields(killed.stale)
        comparison.append((name, f'{n["mixed_ticks"]} / {n["ticks"]}',
                           f'{k["mixed_ticks"]} / {k["ticks"]}', error["max"],
                           error["lateral_miss_at_5m_max_mm"],
                           int(k["read_fail"]) + int(stale["stale_ticks"]), k["last_gen"]))
    summary = {fields(record)["mode"]: fields(record)
               for record, _ in matches(kill, r"^\[killbench\] RESULT mode=")}
    trials = []
    for mode, name in MODES.items():
        data = summary[mode]
        trials.append((name, data["trials(kills)"], data["reads_attempted"], data["MIXED_READS"],
                       data["stale_reads"], data["read_fail"], data["NOT_recovered"]))
    storm_rows = []
    for mode, name in (("baseline", MODES["baseline"]), ("calibswitch", MODES["calibswitch"])):
        record, _ = one(minimal, rf"^\[storm\] {mode}\(")
        stats = fields(record)
        storm_rows.append((name, stats["reads"], stats["MIXED_PAIRS"]))
    tables = [
        Table("Control-loop comparison",
              ("Source", "Normal mixed / ticks", "Kill mixed / ticks", "Kill max error (°)",
               "Kill max error at 5 m (mm)", "Kill ticks without fresh value", "Kill last gen"),
              comparison, f"Logs: {ALT_LOG} and {MUTEX_LOG} (both mutex rows). One run per condition and source."),
        Table("Seeded random writer kills",
              ("Source", "Kills", "Reads attempted", "Mixed reads", "No fresh pair", "Read errors",
               "Legacy recovery check failed"), trials,
              f'Log: {KILL_LOG}. Seed {summary["baseline"]["seed"]}. Legacy check required a '
              "successful writer exit and one subsequent consistent read."),
        Table("Minimal proof stress test", ("Source", "Reads", "Mixed pairs"), storm_rows,
              f"Log: {minimal[0].source}. This run records aggregate counts."),
    ]
    names = {**MODES, "rename_checked": "Generation-checked rename"}
    restart_rows = []
    for record, _ in matches(restarts, r"^\[killbench\] RESULT mode="):
        data = fields(record)
        restart_rows.append((names[data["mode"]], data["seed"], data["pace_us"], data["reads_attempted"],
                             data["writer_updates"], data["kills_mid_update"], data["kills_in_write_or_lock"],
                             data["MIXED_READS"], data["stale_reads"], data["read_fail"],
                             f'{data["recovered_after_restart"]}/{data["trials(kills)"]}',
                             data["wedged(restart_writer_blocked)"], data["restart_not_fresh"],
                             data["restart_error"], data["restart_previous"], data["restart_invalid"]))
    tables.append(Table("V2 exact-generation recovery",
                        ("Source", "Seed", "Sleep (µs)", "Read attempts", "Writer updates", "Mid-update kills",
                         "In-write/lock kills", "Mixed", "No fresh pair", "Read error", "Exact restart",
                         "Writer timeout", "Restart no fresh pair", "Restart error", "Previous pair",
                         "Invalid or unexpected pair"), restart_rows,
                        f"Log: {RESTART_LOG}. Equal read and kill counts per seed and pacing condition. "
                        "Phase flags were sampled after the writer was reaped."))
    applications = {}
    for record, _ in matches(operator, r"^\[profile\] applied tick="):
        data = fields(record)
        applications[data["gen"]] = data
    applied_rows = []
    for record, _ in matches(operator, r"^\[latency\] gen="):
        data = fields(record)
        profile = applications[data["gen"]]
        applied_rows.append((data["gen"], profile["yaw_mdeg"], profile["toff_us"], profile["tick"],
                             data["publish_to_apply_ms"], data["nominal_tick_periods"]))
    tables.append(Table("Operator profile application",
                        ("Gen", "Yaw (mdeg)", "Offset (µs)", "Apply tick", "Publish to apply (ms)",
                         "Nominal tick periods"), applied_rows,
                        f"Log: {OPERATOR_LOG}. QEMU guest clock, 10 ms nominal tick, per-open consumer."))
    if checks:
        check_rows = [(match[4], match[3], match[2], match[1]) for _, match in
                      matches(checks, r"^(PASS|FAIL) exit=(\d+) want=(\d+) :: (.*)$")]
        if not check_rows:
            raise ValueError(f"{checks[0].source}: missing CLI check results")
        passed = sum(row[-1] == "PASS" for row in check_rows)
        tables.append(Table(f"CLI checks ({passed}/{len(check_rows)} passed)",
                            ("Command", "Expected exit", "Actual exit", "Result"), check_rows,
                            f"Log: {checks[0].source}."))
    return tables


def html_report(svg, tables):
    return (
        '<!doctype html>\n<html lang="en"><head><meta charset="utf-8">\n'
        '<meta name="viewport" content="width=device-width, initial-scale=1">\n'
        '<title>CalibSwitch · Guest evidence</title>\n'
        '<style>body{margin:0;background:#e8eef4;color:#172b40;font:15px/1.5 system-ui,sans-serif}'
        'main{max-width:1040px;margin:auto;padding:clamp(12px,3vw,36px)}'
        '.scroll{overflow-x:auto}.timeline svg{display:block;width:100%;height:auto;min-width:760px}'
        'table{border-collapse:collapse;width:100%;background:#f5f8fc;font-variant-numeric:tabular-nums}'
        'caption{text-align:left;font-size:18px;font-weight:700;padding:14px 0 8px}'
        'th,td{text-align:left;padding:8px 12px;border-bottom:1px solid #cdd9e5}'
        'thead{background:#dce7f1}thead th{font-size:13px}p{font-size:13px;color:#465c71}</style>\n'
        '</head><body><main>\n<div class="timeline scroll">' + svg + '</div>\n'
        + "\n".join(table.html() for table in tables) + "\n</main></body></html>\n"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host-logs", type=Path,
                        help="prefer calib_min.log, demo.log and checks.log from this directory when present")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "reports")
    args = parser.parse_args()
    logs = ROOT / "logs"

    def capture(host_name, bundled_name):
        if args.host_logs is not None:
            path = args.host_logs.resolve() / host_name
            if path.is_file():
                return read_log(path)
        path = logs / bundled_name
        return read_log(path) if path.is_file() else []

    try:
        minimal = capture("calib_min.log", "calib_min.log")
        demo = capture("demo.log", "demo_qemu_x86_64_20261202.log")
        checks = capture("checks.log", "cli_checks_v2_qemu_20261203.log")
        if not minimal:
            raise ValueError("calib_min.log is required")
        primary_runs = control_runs(logs / ALT_LOG)
        runs = {**primary_runs, **control_runs(logs / MUTEX_LOG)}
        tables = result_tables(runs, read_log(logs / KILL_LOG), minimal, checks,
                               read_log(logs / RESTART_LOG), read_log(logs / OPERATOR_LOG))
        svg = timeline(primary_runs, minimal, demo)
        report = html_report(svg, tables)
        markdown = ("# CalibSwitch guest results\n\n"
                    "Captured on QNX 8.0 x86-64 under QEMU TCG with synthetic input.\n\n"
                    + "\n".join(table.markdown() for table in tables))
        output = args.output_dir.resolve()
        output.mkdir(parents=True, exist_ok=True)
        for name, content in (("timeline.svg", svg), ("timeline.html", report), ("results.md", markdown)):
            path = output / name
            path.write_text(content, encoding="utf-8")
            print(path)
    except (OSError, ValueError, KeyError, IndexError) as exc:
        parser.exit(1, f"reproduce: {exc}\n")


if __name__ == "__main__":
    main()
