"""序列 CSV 数据集和报告兼容进程。只从应用解出的私有目录加载旧版纯计算模块。"""
import io
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from automation import sequence_dataset, seq_report, junit_report


def export(req):
    """把一次运行快照写成报告字节，最终文件由 Qt 原子写入。"""
    tr = req["strings"]
    summary = req["summary"]
    rounds = summary["round_list"]
    multi = summary["loops"] > 1 or bool(summary.get("csv_path"))
    checksums = req["checksums"]
    modes = req["modes"]

    def detail(res):
        key = res.get("detail_key")
        return tr.get(key, key) if key else res.get("detail", "")

    fmt = req["format"]
    if fmt == "xml":
        last = rounds[-1]
        cases = junit_report.cases_from_snapshot(
            last["step_defs"], last["steps"], summary, detail_resolver=detail)
        return junit_report.build_junit_xml("CommTool.Sequence", cases, summary).encode("utf-8")

    meta = [
        (tr["seq_report_time"], summary["started_at"]),
        (tr["seq_report_finished"], summary["finished_at"]),
        (tr["seq_report_version"], "CommTool " + summary["version"]),
        (tr["seq_report_params"], tr["seq_report_params_val"].format(
            loops=summary["loops"], steps=summary["step_count"],
            stop=tr["seq_stop_on_fail"] if summary["stop_on_fail"] else "-")),
    ]
    line = req["line"]
    csv = summary.get("csv_path")
    if csv:
        meta.append((tr["seq_report_csv_file"], csv))
        line += " | " + tr["seq_report_csv_src"].format(path=csv)

    header = []
    if multi:
        header.append(tr["seq_report_round"])
        if csv:
            header += [tr["seq_report_csv_row"], tr["seq_report_csv_label"]]
    header += ["#", tr["seq_col_name"], tr["seq_col_send"]]
    if not multi:
        header.append(tr["seq_col_cs"])
    header.append(tr["seq_col_expect"])
    if not multi:
        header += [tr["seq_col_mode"], tr["seq_col_timeout"]]
    header += [tr["seq_col_result"], tr["seq_report_elapsed"], tr["seq_report_detail"]]

    body = []
    for row in rounds:
        n = 0
        for step, res in zip(row["step_defs"], row["steps"]):
            enabled = step.get("on", True)
            if multi and not enabled:
                continue
            n += 1
            status = res["status"]
            key = {"fail": "seq_report_fail", "skip": "seq_report_skip"}.get(status, "seq_st_" + status)
            attempt = res.get("attempt", 1)
            display = tr[key].format(n=attempt)
            if attempt > 1 and status in ("pass", "sent", "fail"):
                display += " " + tr["seq_attempt"].format(n=attempt)
            frames = " ".join(f"{label}={res[key]}" for key, label in (
                ("tx", "TX"), ("rx_hex", "RX")) if res.get(key))
            desc = " | ".join(filter(None, (detail(res), frames)))
            send = step.get("send", "") + (" (HEX)" if step.get("send_hex") else "")
            expect = step.get("expect", "").strip()
            cells = []
            if multi:
                cells.append(row["round"])
                if csv:
                    cells += [row["csv_row"], row["csv_label"]]
            cells += [n, step.get("name", ""), send]
            if multi:
                cells.append(expect or "-")
            else:
                cells += [checksums[step.get("cs", 0)],
                          expect + (" (HEX)" if step.get("expect_hex") else "") if expect else "—",
                          modes[step.get("mode", 0)] if expect else "—",
                          "%dms" % step.get("timeout", 1000)]
            cells += [display, "%dms" % res["ms"], desc]
            css = "fail" if status == "fail" else "ok" if status in ("pass", "sent", "skip") else ""
            body.append({"cells": cells, "cls": css if enabled else ""})

    title = tr["seq_report_title"]
    if fmt == "xlsx":
        result = io.BytesIO()
        seq_report.build_xlsx(title, meta, line, header, body, result)
        return result.getvalue()
    if fmt == "csv":
        return seq_report.build_csv(title, meta, line, header, body).encode("utf-8-sig")
    return seq_report.build_html(title, meta, line, summary["pass"], header, body).encode("utf-8")


def process(req):
    if "dataset" in req:
        try:
            dataset = sequence_dataset.load_dataset(req["dataset"])
            dataset["status"] = sequence_dataset.dataset_status(dataset)
            for row in dataset["rows"]:
                del row["raw"]
        except sequence_dataset.DatasetError as exc:
            dataset = {"error": req["strings"][exc.code].format(**exc.kwargs)}
        return json.dumps(dataset, ensure_ascii=False).encode("utf-8")
    return export(req)


if __name__ == "__main__":
    try:
        sys.stdout.buffer.write(process(json.load(sys.stdin.buffer)))
    except Exception as exc:
        print(str(exc), file=sys.stderr)
        sys.exit(1)
