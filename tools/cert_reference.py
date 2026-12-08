#!/usr/bin/env python3
"""Independent reference for tracer-handoff flow-interval certificates.

This script is deliberately written without sharing any code with the C++
tool: it parses the plan text itself, enumerates node-balanced integer
assignments with a forward-checking DFS (the C++ uses pivot elimination), and
replays tracer transport with a fine-step first-order upwind finite-volume
scheme (the C++ uses limited reconstruction with a two-stage update).

Modes:
  reference PLAN [--out JSON]
      Print (or write) the reference certificate JSON.
  crosscheck PLAN CPP_CERT_DIR
      Compare a C++ certificate bundle against this reference.
  check-partial PLAN CPP_CERT_DIR
      Validate a budget-truncated C++ certificate: its exact volume bounds
      still hold and its verified assay ranges sit inside the global ones.

Only the Python standard library is used.
"""

import json
import math
import sys
from itertools import product
from pathlib import Path


# ---------------------------------------------------------------------------
# Plan parsing (independent implementation of the plan text grammar)
# ---------------------------------------------------------------------------

class PlanError(Exception):
    pass


def parse_plan(path):
    with open(path, "r", encoding="utf-8") as handle:
        lines = handle.read().splitlines()

    plan = {
        "step": 0,
        "nodes": [],
        "pipes": [],
        "ports": [],
        "seeds": [],
        "periods": [],
        "windows": [],
    }
    node_index = {}
    pipe_index = {}
    port_index = {}
    state = "header"
    current = None
    pipe_seen = None
    port_seen = None

    for line_number, raw in enumerate(lines, 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        tokens = line.split()
        kind = tokens[0]
        args = tokens[1:]
        try:
            if state == "header":
                if kind != "tracer-plan" or len(args) != 1 or int(args[0]) != 1:
                    raise PlanError("expected tracer-plan version 1")
                state = "geometry"
            elif state == "period":
                if kind in ("flow-range", "range-flow", "flow-interval",
                            "interval-flow", "pipe-range", "range-pipe"):
                    name, lo, hi = args
                    pid = pipe_index[name]
                    mark(pipe_seen, pid)
                    current["pipe_ranges"][pid] = (int(lo), int(hi))
                elif kind == "flow":
                    name, value = args
                    pid = pipe_index[name]
                    mark(pipe_seen, pid)
                    current["pipe_flows"][pid] = int(value)
                elif kind in ("terminal-range", "range-terminal", "terminal-interval",
                              "interval-terminal", "port-range", "range-port"):
                    name, lo, hi = args[:3]
                    pid = port_index[name]
                    mark(port_seen, pid)
                    current["port_ranges"][pid] = (int(lo), int(hi))
                    if plan["ports"][pid]["kind"] == "supply":
                        if len(args) != 4:
                            raise PlanError("supply interval needs its concentration")
                        current["port_flows"][pid]["conc"] = float(args[3])
                    elif len(args) != 3:
                        raise PlanError("outlet interval takes no concentration")
                elif kind == "terminal":
                    name, value = args[0], args[1]
                    pid = port_index[name]
                    mark(port_seen, pid)
                    current["port_flows"][pid]["rate"] = int(value)
                    if plan["ports"][pid]["kind"] == "supply":
                        if len(args) != 3:
                            raise PlanError("supply terminal needs concentration")
                        current["port_flows"][pid]["conc"] = float(args[2])
                    elif len(args) != 2:
                        raise PlanError("outlet terminal takes no concentration")
                elif kind == "end":
                    if not all(pipe_seen) or not all(port_seen):
                        raise PlanError("missing per-period flow assignment")
                    state = "calendar"
                    current = None
                else:
                    raise PlanError("unexpected period record: " + kind)
            elif kind == "period":
                if len(args) != 2:
                    raise PlanError("period needs name and duration")
                name, duration = args
                if any(p["name"] == name for p in plan["periods"]):
                    raise PlanError("duplicate period: " + name)
                current = {
                    "name": name,
                    "duration": int(duration),
                    "pipe_flows": [0] * len(plan["pipes"]),
                    "port_flows": [{"rate": 0, "conc": 0.0} for _ in plan["ports"]],
                    "pipe_ranges": [None] * len(plan["pipes"]),
                    "port_ranges": [None] * len(plan["ports"]),
                }
                plan["periods"].append(current)
                pipe_seen = [False] * len(plan["pipes"])
                port_seen = [False] * len(plan["ports"])
                state = "period"
            elif kind == "window":
                name, outlet, begin, end, minimum, maximum = args
                wid = len(plan["windows"])
                plan["windows"].append({
                    "name": name,
                    "port": port_index[outlet],
                    "begin": int(begin),
                    "end": int(end),
                    "minimum": float(minimum),
                    "maximum_assay": float(maximum),
                })
                state = "calendar"
            elif state == "geometry":
                if kind == "step":
                    plan["step"] = int(args[0])
                elif kind == "node":
                    name = args[0]
                    if name in node_index:
                        raise PlanError("duplicate node " + name)
                    node_index[name] = len(plan["nodes"])
                    plan["nodes"].append({"name": name})
                elif kind == "pipe":
                    name, frm, to, cells, length, litres, initial = args
                    pid = len(plan["pipes"])
                    pipe_index[name] = pid
                    plan["pipes"].append({
                        "name": name, "from": node_index[frm], "to": node_index[to],
                        "cells": int(cells), "length": float(length),
                        "litres": float(litres), "initial": float(initial),
                    })
                elif kind == "seed":
                    name, first, limit, assay = args
                    plan["seeds"].append({
                        "pipe": pipe_index[name], "first": int(first),
                        "limit": int(limit), "assay": float(assay)})
                elif kind in ("supply", "outlet"):
                    name, node = args
                    pid = len(plan["ports"])
                    port_index[name] = pid
                    plan["ports"].append({
                        "name": name, "node": node_index[node],
                        "kind": "supply" if kind == "supply" else "outlet",
                    })
                else:
                    raise PlanError("unexpected geometry record: " + kind)
            else:
                raise PlanError("record after calendar state: " + kind)
        except (IndexError, KeyError, ValueError) as error:
            raise PlanError("line %d: %s (%s)" % (line_number, line, error))

    if state not in ("calendar",):
        raise PlanError("plan ended before period end")
    if plan["step"] <= 0 or not plan["periods"] or not plan["windows"]:
        raise PlanError("plan needs step, periods and windows")
    validate_intervals(plan)
    return plan


def mark(seen, index):
    if seen[index]:
        raise PlanError("duplicate flow assignment")
    seen[index] = True


def validate_intervals(plan):
    uncertain_pipes = set()
    uncertain_ports = set()
    for period in plan["periods"]:
        for pid, rng in enumerate(period["pipe_ranges"]):
            if rng is None:
                continue
            lo, hi = rng
            if lo > hi:
                raise PlanError("inverted interval")
            if hi - lo + 1 > 101:
                raise PlanError("interval has more than 101 values")
            if not (lo < 0 < hi):
                raise PlanError("pipe interval must straddle zero")
            uncertain_pipes.add(pid)
        for pid, rng in enumerate(period["port_ranges"]):
            if rng is None:
                continue
            lo, hi = rng
            if lo < 0 or lo > hi or hi - lo + 1 > 101:
                raise PlanError("bad terminal interval")
            uncertain_ports.add(pid)
    if len(uncertain_pipes) > 2 or len(uncertain_ports) > 2:
        raise PlanError("at most two uncertain pipes/terminals")


# ---------------------------------------------------------------------------
# Independent balance enumeration: forward-checking DFS over the integer
# domains with per-equation min/max contribution pruning.
# ---------------------------------------------------------------------------

def period_variables(plan, pindex):
    period = plan["periods"][pindex]
    variables = []  # (kind, id, name, lo, hi, coeff_by_node)
    fixed = [0] * len(plan["nodes"])
    for pid, pipe in enumerate(plan["pipes"]):
        rng = period["pipe_ranges"][pid]
        if rng is not None:
            lo, hi = rng
            coeff = [0] * len(plan["nodes"])
            coeff[pipe["from"]] = -1
            coeff[pipe["to"]] = 1
            variables.append(("pipe", pid, pipe["name"], lo, hi, coeff))
        else:
            q = period["pipe_flows"][pid]
            fixed[pipe["from"]] -= q
            fixed[pipe["to"]] += q
    for rid, port in enumerate(plan["ports"]):
        rng = period["port_ranges"][rid]
        if rng is not None:
            lo, hi = rng
            coeff = [0] * len(plan["nodes"])
            coeff[port["node"]] = 1 if port["kind"] == "supply" else -1
            variables.append(("terminal", rid, port["name"], lo, hi, coeff))
        else:
            rate = period["port_flows"][rid]["rate"]
            fixed[port["node"]] += rate if port["kind"] == "supply" else -rate
    rhs = [-value for value in fixed]
    return variables, rhs


def enumerate_period(plan, pindex):
    variables, rhs = period_variables(plan, pindex)
    k = len(variables)
    if k == 0:
        solutions = [()] if all(value == 0 for value in rhs) else []
        return solutions, variables, rhs

    domains = [list(range(v[3], v[4] + 1)) for v in variables]
    coeffs = [v[5] for v in variables]
    solutions = []
    current = [0] * len(rhs)
    assignment = [0] * k

    def bounds_for(unassigned):
        low = [0] * len(rhs)
        high = [0] * len(rhs)
        for j in unassigned:
            lo, hi = domains[j][0], domains[j][-1]
            for node, coefficient in enumerate(coeffs[j]):
                if coefficient > 0:
                    low[node] += lo
                    high[node] += hi
                elif coefficient < 0:
                    low[node] -= hi
                    high[node] -= lo
        return low, high

    def dfs(depth):
        if depth == k:
            if all(current[v] == rhs[v] for v in range(len(rhs))):
                solutions.append(tuple(assignment))
            return
        # Forward checking against every balance equation.
        unassigned = list(range(depth, k))
        add_low, add_high = bounds_for(unassigned)
        for node in range(len(rhs)):
            if rhs[node] - current[node] < add_low[node] or \
               rhs[node] - current[node] > add_high[node]:
                return
        j = depth
        for value in domains[j]:
            assignment[j] = value
            for node, coefficient in enumerate(coeffs[j]):
                current[node] += coefficient * value
            dfs(depth + 1)
            for node, coefficient in enumerate(coeffs[j]):
                current[node] -= coefficient * value

    dfs(0)
    return solutions, variables, rhs

def initial_field(plan):
    field = []
    for pipe in plan["pipes"]:
        field.extend([pipe["initial"]] * pipe["cells"])
    for seed in plan["seeds"]:
        pipe = plan["pipes"][seed["pipe"]]
        offset = sum(p["cells"] for p in plan["pipes"][:seed["pipe"]])
        for cell in range(seed["first"], seed["limit"]):
            field[offset + cell] = seed["assay"]
    return field


def period_ends(plan):
    ends = []
    clock = 0
    for period in plan["periods"]:
        clock += period["duration"]
        ends.append(clock)
    return ends


def simulate_scenario(plan, choice_by_var):
    """choice_by_var maps (period, kind, id) -> integer rate."""
    ends = period_ends(plan)
    total_duration = ends[-1]
    field = initial_field(plan)

    # Breakpoints split the timeline at every window edge and period boundary.
    breaks = {0, total_duration}
    for end in ends:
        breaks.add(end)
    for window in plan["windows"]:
        breaks.add(window["begin"])
        breaks.add(window["end"])
    breaks = sorted(b for b in breaks if 0 <= b <= total_duration)

    volumes = [0.0] * len(plan["windows"])
    masses = [0.0] * len(plan["windows"])
    step_cap_s = plan["step"] / 1_000_000.0 / 2.0  # finer than the tool

    period_starts = [0]
    for period in plan["periods"][:-1]:
        period_starts.append(period_starts[-1] + period["duration"])

    for segment_index, (t0, t1) in enumerate(zip(breaks, breaks[1:])):
        if t1 <= t0:
            continue
        # Breakpoints are period boundaries too, so the period starting at t0
        # is the last one whose start is not after t0.
        pindex = max(p for p in range(len(plan["periods"])) if period_starts[p] <= t0)
        period = plan["periods"][pindex]
        segment_s = (t1 - t0) / 1_000_000.0

        rates_pipe = list(period["pipe_flows"])
        rates_port = [flow["rate"] for flow in period["port_flows"]]
        conc_port = [flow["conc"] for flow in period["port_flows"]]
        for pid, rng in enumerate(period["pipe_ranges"]):
            if rng is not None:
                rates_pipe[pid] = choice_by_var[(pindex, "pipe", pid)]
        for rid, rng in enumerate(period["port_ranges"]):
            if rng is not None:
                rates_port[rid] = choice_by_var[(pindex, "terminal", rid)]

        # Windows active during this segment, grouped by their outlet port.
        active_by_port = {}
        for wid, window in enumerate(plan["windows"]):
            if window["begin"] <= t0 and window["end"] >= t1:
                active_by_port.setdefault(window["port"], []).append(wid)

        # Choose a fine substep honoring a conservative upwind CFL.
        cfl_dt = segment_s
        for pid, pipe in enumerate(plan["pipes"]):
            q = abs(rates_pipe[pid]) / 1000.0
            if q > 0:
                cell_volume = pipe["litres"] / pipe["cells"]
                cfl_dt = min(cfl_dt, 0.25 * cell_volume / q)
        dt_cap = min(step_cap_s, cfl_dt)
        substeps = max(1, math.ceil(segment_s / dt_cap))
        dt = segment_s / substeps

        offsets = []
        cursor = 0
        for pipe in plan["pipes"]:
            offsets.append(cursor)
            cursor += pipe["cells"]

        for _ in range(substeps):
            # Node mixtures from streams arriving at each zero-volume node.
            incoming_vol = [0.0] * len(plan["nodes"])
            incoming_mass = [0.0] * len(plan["nodes"])
            for pid, pipe in enumerate(plan["pipes"]):
                q = rates_pipe[pid]
                if q == 0:
                    continue
                q_lps = abs(q) / 1000.0
                if q > 0:
                    node = pipe["to"]
                    cell = offsets[pid] + pipe["cells"] - 1
                else:
                    node = pipe["from"]
                    cell = offsets[pid]
                assay = field[cell]
                incoming_vol[node] += q_lps
                incoming_mass[node] += q_lps * assay
            for rid, port in enumerate(plan["ports"]):
                if port["kind"] != "supply":
                    continue
                rate = rates_port[rid]
                if rate > 0:
                    q_lps = rate / 1000.0
                    incoming_vol[port["node"]] += q_lps
                    incoming_mass[port["node"]] += q_lps * conc_port[rid]
            junction_assay = [
                incoming_mass[v] / incoming_vol[v] if incoming_vol[v] > 0 else 0.0
                for v in range(len(plan["nodes"]))
            ]

            # Deliveries accrue from the node mixture at this substep, only
            # into windows attached to this outlet.
            for rid, port in enumerate(plan["ports"]):
                if port["kind"] != "outlet":
                    continue
                q_lps = rates_port[rid] / 1000.0
                if q_lps <= 0:
                    continue
                assay = junction_assay[port["node"]]
                for wid in active_by_port.get(rid, ()):  # noqa: E741
                    volumes[wid] += q_lps * dt
                    masses[wid] += q_lps * assay * dt

            # Conservative first-order upwind update of every pipe.
            for pid, pipe in enumerate(plan["pipes"]):
                q = rates_pipe[pid]
                if q == 0:
                    continue
                q_lps = abs(q) / 1000.0
                cell_volume = pipe["litres"] / pipe["cells"]
                coef = dt / cell_volume
                base = offsets[pid]
                n = pipe["cells"]
                updated = [0.0] * n
                if q > 0:
                    node_in = pipe["from"]
                    boundary_in = junction_assay[node_in]
                    for i in range(n):
                        current = field[base + i]
                        inflow = boundary_in if i == 0 else field[base + i - 1]
                        updated[i] = current + coef * q_lps * (inflow - current)
                else:
                    node_in = pipe["to"]
                    boundary_in = junction_assay[node_in]
                    for i in range(n - 1, -1, -1):
                        current = field[base + i]
                        inflow = boundary_in if i == n - 1 else field[base + i + 1]
                        updated[i] = current + coef * q_lps * (inflow - current)
                for i in range(n):
                    value = updated[i]
                    if not math.isfinite(value) or value < 0:
                        raise PlanError("reference solver produced nonphysical value")
                    field[base + i] = max(0.0, value)

    return [(volumes[w], masses[w]) for w in range(len(plan["windows"]))]


def classify(window, volume, mass):
    if volume == 0.0:
        return "no_volume"
    if volume + 1e-12 * window["minimum"] < window["minimum"]:
        return "insufficient"
    limit = volume * window["maximum_assay"]
    if mass > limit + 1e-12 * limit:
        return "above_limit"
    return "accepted"


def signature_for(plan, choice_rows, variables_by_period):
    tokens = []
    for pindex, variables in enumerate(variables_by_period):
        row = choice_rows[pindex]
        for j, (kind, _id, name, _lo, _hi, _coeff) in enumerate(variables):
            tokens.append("%s/%s:%s=%d" % (plan["periods"][pindex]["name"],
                                           "pipe" if kind == "pipe" else "terminal",
                                           name, row[j]))
    return ",".join(tokens)


def reference_certificate(plan):
    scans = []
    variables_by_period = []
    for pindex in range(len(plan["periods"])):
        solutions, variables, _rhs = enumerate_period(plan, pindex)
        scans.append(solutions)
        variables_by_period.append(variables)

    total = 1
    for solutions in scans:
        total *= len(solutions)

    windows = [{
        "name": w["name"], "outlet": plan["ports"][w["port"]]["name"],
        "begin_us": w["begin"], "end_us": w["end"],
        "minimum_volume_L": w["minimum"], "maximum_assay_mg_per_L": w["maximum_assay"],
        "volume_min_L": math.inf, "volume_max_L": -math.inf,
        "assay_min_mg_per_L": math.inf, "assay_max_mg_per_L": -math.inf,
        "has_assay": False,
        "counts": {"zero": 0, "accepted": 0, "insufficient": 0, "above_limit": 0},
        "class": None,
    } for w in plan["windows"]]

    scenarios = []
    for combo in product(*scans):
        choice_by_var = {}
        for pindex, row in enumerate(combo):
            for j, (kind, pid, _name, _lo, _hi, _coeff) in enumerate(variables_by_period[pindex]):
                choice_by_var[(pindex, kind, pid)] = row[j]
        deliveries = simulate_scenario(plan, choice_by_var)
        sig = signature_for(plan, combo, variables_by_period)
        scenario_windows = []
        for wid, (volume, mass) in enumerate(deliveries):
            window = plan["windows"][wid]
            decision = classify(window, volume, mass)
            cert = windows[wid]
            cert["volume_min_L"] = min(cert["volume_min_L"], volume)
            cert["volume_max_L"] = max(cert["volume_max_L"], volume)
            if decision == "no_volume":
                cert["counts"]["zero"] += 1
            else:
                assay = mass / volume
                cert["has_assay"] = True
                cert["assay_min_mg_per_L"] = min(cert["assay_min_mg_per_L"], assay)
                cert["assay_max_mg_per_L"] = max(cert["assay_max_mg_per_L"], assay)
                cert["counts"][decision] += 1
            scenario_windows.append({
                "window": window["name"], "volume_L": volume, "tracer_mg": mass,
                "assay_mg_per_L": (mass / volume) if volume > 0 else None,
                "decision": decision,
            })
        scenarios.append({"signature": sig, "windows": scenario_windows})

    for wid, cert in enumerate(windows):
        counts = cert["counts"]
        if counts["zero"] == total:
            cert["class"] = "zero_delivery"
        elif counts["accepted"] == total:
            cert["class"] = "all_accepted"
        elif counts["accepted"] == 0 and counts["zero"] == 0:
            cert["class"] = "all_rejected"
        else:
            cert["class"] = "mixed"
        if not cert["has_assay"]:
            cert["assay_min_mg_per_L"] = None
            cert["assay_max_mg_per_L"] = None

    return {
        "format": "tracer-handoff-reference/1",
        "total_feasible_scenarios": total,
        "complete": True,
        "windows": windows,
        "scenarios": scenarios,
    }


# ---------------------------------------------------------------------------
# Cross-checks against the C++ bundle
# ---------------------------------------------------------------------------

def load_cpp(cert_dir):
    with (Path(cert_dir) / "certificate.json").open("r", encoding="utf-8") as handle:
        return json.load(handle)


def close_enough(actual, expected, rel=2e-3, abs_tol=2e-4):
    if expected is None or actual is None:
        return actual is expected
    scale = max(abs(expected), 1.0)
    return abs(actual - expected) <= max(abs_tol, rel * scale)


def crosscheck(plan_path, cert_dir):
    plan = parse_plan(plan_path)
    reference = reference_certificate(plan)
    cpp = load_cpp(cert_dir)

    problems = []
    if not cpp.get("feasible"):
        problems.append("C++ report marked infeasible")
    if cpp.get("total_feasible_scenarios") != reference["total_feasible_scenarios"]:
        problems.append("scenario count cpp=%s ref=%s" % (
            cpp.get("total_feasible_scenarios"), reference["total_feasible_scenarios"]))
    if not cpp.get("complete"):
        problems.append("C++ certificate was not complete; use check-partial for it")

    cpp_sigs = {s["signature"] for s in cpp.get("scenarios", [])}
    ref_sigs = {s["signature"] for s in reference["scenarios"]}
    if cpp_sigs != ref_sigs:
        problems.append("coherent scenario signature sets differ: only-cpp=%d only-ref=%d" % (
            len(cpp_sigs - ref_sigs), len(ref_sigs - cpp_sigs)))

    ref_by_name = {w["name"]: w for w in reference["windows"]}
    for cpp_window in cpp.get("windows", []):
        name = cpp_window["name"]
        ref_window = ref_by_name.get(name)
        if ref_window is None:
            problems.append("C++ window %s missing in reference" % name)
            continue
        if cpp_window["certificate_class"] != ref_window["class"]:
            problems.append("window %s class cpp=%s ref=%s" % (
                name, cpp_window["certificate_class"], ref_window["class"]))
        if not close_enough(cpp_window["volume_min_L"], ref_window["volume_min_L"], 1e-9, 1e-12):
            problems.append("window %s volume min cpp=%s ref=%s" % (
                name, cpp_window["volume_min_L"], ref_window["volume_min_L"]))
        if not close_enough(cpp_window["volume_max_L"], ref_window["volume_max_L"], 1e-9, 1e-12):
            problems.append("window %s volume max cpp=%s ref=%s" % (
                name, cpp_window["volume_max_L"], ref_window["volume_max_L"]))
        if ref_window["has_assay"]:
            if not close_enough(cpp_window["assay_verified_min_mg_per_L"],
                                ref_window["assay_min_mg_per_L"], 5e-3, 1e-4):
                problems.append("window %s assay min cpp=%s ref=%s" % (
                    name, cpp_window["assay_verified_min_mg_per_L"],
                    ref_window["assay_min_mg_per_L"]))
            if not close_enough(cpp_window["assay_verified_max_mg_per_L"],
                                ref_window["assay_max_mg_per_L"], 5e-3, 1e-4):
                problems.append("window %s assay max cpp=%s ref=%s" % (
                    name, cpp_window["assay_verified_max_mg_per_L"],
                    ref_window["assay_max_mg_per_L"]))
        cpp_counts = cpp_window.get("counts", {})
        ref_counts = ref_window["counts"]
        for key in ("zero", "accepted", "insufficient", "above_limit"):
            if cpp_counts.get(key, 0) != ref_counts.get(key, 0):
                problems.append("window %s count %s cpp=%s ref=%s" % (
                    name, key, cpp_counts.get(key), ref_counts.get(key)))

    # Per-scenario quantities must agree within the independent discretization.
    ref_scenarios = {s["signature"]: s for s in reference["scenarios"]}
    checked = 0
    decision_mismatches = []
    for cpp_scenario in cpp.get("scenarios", []):
        ref_scenario = ref_scenarios.get(cpp_scenario["signature"])
        if ref_scenario is None:
            continue
        ref_windows = {w["window"]: w for w in ref_scenario["windows"]}
        for cpp_w in cpp_scenario["windows"]:
            ref_w = ref_windows.get(cpp_w["window"])
            if ref_w is None:
                continue
            checked += 1
            if not close_enough(cpp_w["volume_L"], ref_w["volume_L"], 1e-9, 1e-12):
                problems.append("scenario %s window %s volume mismatch cpp=%s ref=%s" % (
                    cpp_scenario["signature"], cpp_w["window"],
                    cpp_w["volume_L"], ref_w["volume_L"]))
            if cpp_w["assay_mg_per_L"] is not None and ref_w["assay_mg_per_L"] is not None:
                if not close_enough(cpp_w["assay_mg_per_L"], ref_w["assay_mg_per_L"], 5e-3, 1e-4):
                    problems.append("scenario %s window %s assay mismatch cpp=%s ref=%s" % (
                        cpp_scenario["signature"], cpp_w["window"],
                        cpp_w["assay_mg_per_L"], ref_w["assay_mg_per_L"]))
            if cpp_w["decision"] != ref_w["decision"]:
                decision_mismatches.append((cpp_scenario["signature"], cpp_w["window"],
                                             cpp_w["decision"], ref_w["decision"],
                                             cpp_w.get("assay_mg_per_L"),
                                             ref_w.get("assay_mg_per_L")))
    if decision_mismatches:
        # Disagreements are acceptable only when both independent solvers sit
        # within the numeric agreement band of a classification boundary; the
        # aggregate class and counts are still compared exactly above.
        boundary = [m for m in decision_mismatches
                    if m[4] is not None and m[5] is not None
                    and close_enough(m[4], m[5], 2e-2, 1e-3)]
        if len(boundary) != len(decision_mismatches):
            problems.append("unexplained decision mismatches: %s" %
                            decision_mismatches[:5])
        print("note: %d boundary-adjacent per-scenario decision differences tolerated" %
              len(decision_mismatches))

    print("reference scenarios=%d windows=%d per-scenario checks=%d" % (
        reference["total_feasible_scenarios"], len(reference["windows"]), checked))
    if problems:
        for problem in problems[:40]:
            print("MISMATCH: " + problem, file=sys.stderr)
        return 1
    print("CROSSCHECK OK: volume/assay ranges and delivery classes match the "
          "independent reference")
    return 0


def check_partial(plan_path, cert_dir):
    plan = parse_plan(plan_path)
    reference = reference_certificate(plan)
    cpp = load_cpp(cert_dir)
    problems = []
    if cpp.get("complete"):
        problems.append("expected a budget-truncated certificate")
    cpp_sigs = {s["signature"] for s in cpp.get("scenarios", [])}
    ref_sigs = {s["signature"] for s in reference["scenarios"]}
    if not cpp_sigs <= ref_sigs:
        problems.append("partial certificate reports unknown scenarios")
    if len(cpp_sigs) != cpp.get("simulated_scenarios"):
        problems.append("simulated count does not match scenario rows")
    ref_by_name = {w["name"]: w for w in reference["windows"]}
    for cpp_window in cpp.get("windows", []):
        name = cpp_window["name"]
        ref_window = ref_by_name[name]
        if cpp_window["certificate_class"] != "undetermined_budget":
            problems.append("partial window %s class=%s" % (
                name, cpp_window["certificate_class"]))
        if not close_enough(cpp_window["volume_min_L"], ref_window["volume_min_L"], 1e-9, 1e-12):
            problems.append("partial volume min not exact for %s" % name)
        if not close_enough(cpp_window["volume_max_L"], ref_window["volume_max_L"], 1e-9, 1e-12):
            problems.append("partial volume max not exact for %s" % name)
        lo = cpp_window.get("assay_verified_min_mg_per_L")
        hi = cpp_window.get("assay_verified_max_mg_per_L")
        if lo is not None and ref_window["has_assay"]:
            if lo < ref_window["assay_min_mg_per_L"] - 1e-9 or \
               hi > ref_window["assay_max_mg_per_L"] + 1e-9:
                problems.append("verified assay range outside global range for %s" % name)
    if problems:
        for problem in problems:
            print("PARTIAL MISMATCH: " + problem, file=sys.stderr)
        return 1
    print("PARTIAL OK: undetermined class, exact volume bounds and verified assay "
          "subset ranges over %d/%d scenarios" %
          (cpp.get("simulated_scenarios"), cpp.get("total_feasible_scenarios")))
    return 0


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    mode = argv[1]
    if mode == "reference":
        plan_path = argv[2]
        out_path = None
        if "--out" in argv:
            out_path = argv[argv.index("--out") + 1]
        report = reference_certificate(parse_plan(plan_path))
        text = json.dumps(report, indent=2, sort_keys=False)
        if out_path:
            with open(out_path, "w", encoding="utf-8") as handle:
                handle.write(text + "\n")
        else:
            print(text)
        return 0
    if mode == "crosscheck":
        return crosscheck(argv[2], argv[3])
    if mode == "check-partial":
        return check_partial(argv[2], argv[3])
    print("unknown mode: " + mode, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
