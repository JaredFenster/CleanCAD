# Guided model repair

Open **File → Repair Guide** to inspect the last completed build. It selects the first failed feature,
marks root failures, lists their messages and the downstream features that consume their inputs, and
shows saved geometric references with their resolution status. Inspection runs in the background and
does not change the model. Missing geometry stays explicitly missing rather than being silently rebound.

Select a reference and choose **Highlight reference** to locate its surviving face/edge or its body.
If it no longer exists, the guide says so. **Edit selected feature** opens its existing feature tool:
replace the missing input or correct its dimension, inspect the preview, then accept or cancel. The
accepted change remains undoable. Agent-owned documents must be released before manual repair.
Reopen the guide after fixing a root failure to reassess downstream errors against the new model.

For agents:

```python
report = d.repair_report()
print(report["first_failure"], report["roots"])
for feature in report["features"]:
    if feature["status"] in ("error", "warning"):
        print(feature["name"], feature["messages"], feature["references"])

# A pointer comes from the report; replacement is a stable reference, not a guessed index.
replacement = d.ref(d.edges().parallel("Z")[0])
preview = d.repair_reference("Round", "/edges/0", replacement, preview=True)
if preview["first_failure"] is None:
    d.repair_reference("Round", "/edges/0", replacement)
```

Preview does not add an undo step or edit the definition. Applying replaces one reference of the same
kind through the normal `feature.edit` operation. Empty/non-reference pointers and a face supplied for
an edge slot are refused. Save and crash recovery use the normal operation journal. Reports also work
on read-only inspection snapshots.

Dependency explanations use declared feature/body/parameter inputs and observed body producers.
They are not a claim to infer every implicit dependency in arbitrary add-ins. A root is a failed feature
with no earlier failed feature in that graph. References whose intermediate state was omitted from a
saved build are marked unavailable; inspection does not rebuild that history automatically. Existing
file-path repair remains in the Reference Manager (`d.find_missing_references` / `d.repair_references`).
