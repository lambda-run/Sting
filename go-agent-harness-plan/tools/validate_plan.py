"""Validate the research/planning artifact, not a Go harness implementation."""
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
errors = []
tasks = json.loads((ROOT/'backlog/tasks.json').read_text())['tasks']
sources = json.loads((ROOT/'research/sources.json').read_text())['sources']
source_ids = {s['id'] for s in sources}
paper_ids = {p['id'] for p in json.loads((ROOT.parent/'c-agent-harness-design/research/papers.json').read_text())['papers']}
ids = {t['id'] for t in tasks}
if len(ids) != len(tasks): errors.append('duplicate task IDs')
baseline = json.loads((ROOT/'research/c-baseline-tasks.json').read_text())
base_ids = {t['id'] for t in baseline}
mapped = [t['original_id'] for t in tasks if t.get('original_id')]
if len(mapped) != 299 or set(mapped) != base_ids: errors.append('incomplete/nonunique baseline mapping')
if len(tasks) != 431: errors.append('unexpected total task count')
new_tasks=json.loads((ROOT/'implementation/tasks.json').read_text())['tasks']
if len(new_tasks)!=84: errors.append('unexpected deep-task count')
if new_tasks != [t for t in tasks if t['id'].startswith('GDX-')]: errors.append('deep task index differs from complete backlog')
if len(source_ids)!=len(sources) or len(sources)!=90: errors.append('source count or uniqueness mismatch')
query_log=json.loads((ROOT/'research/search-log.json').read_text())
if len(query_log['queries'])!=query_log['recorded_query_count'] or query_log['recorded_query_count']!=125: errors.append('query count mismatch')
for t in tasks:
    if t['status'] != 'open': errors.append('incorrect completion status: '+t['id'])
    if not set(t['prerequisites']) <= ids: errors.append('unknown prerequisite: '+t['id'])
    if not set(t['source_ids']) <= source_ids: errors.append('unknown source: '+t['id'])
    if not set(t['paper_ids']) <= paper_ids: errors.append('unknown paper: '+t['id'])
    if len(t['steps']) < 2 or not t['acceptance']: errors.append('missing detail: '+t['id'])
    if not (ROOT/t['file']).is_file(): errors.append('missing task file: '+t['id'])
    if t['id'].startswith('GDX-'):
        if not t.get('failure_cases') or not t.get('proposed_api_surface'): errors.append('missing deep contract: '+t['id'])
        if not t['source_ids']: errors.append('missing API research basis: '+t['id'])
        if (ROOT/t['file']).read_text().count('\n## '+t['id']+'\n')!=1: errors.append('missing or duplicate deep-task heading: '+t['id'])
    if t.get('original_id'):
        original=next(x for x in baseline if x['id']==t['original_id'])
        if original['body'] != t['original_requirement']: errors.append('altered baseline scope: '+t['id'])
byid={t['id']:t for t in tasks}
visiting=set(); done=set()
def visit(tid):
    if tid in visiting: errors.append('dependency cycle at '+tid); return
    if tid in done: return
    visiting.add(tid)
    for dep in byid[tid]['prerequisites']:
        if dep in byid: visit(dep)
    visiting.remove(tid); done.add(tid)
for tid in ids: visit(tid)
links_checked=0
for p in ROOT.rglob('*.md'):
    txt=p.read_text()
    if txt.count('```')%2: errors.append('unclosed code fence: '+str(p.relative_to(ROOT)))
    for target in re.findall(r'\]\(([^\s)]+)\)',txt):
        if target.startswith(('https:','http:','mailto:','#')): continue
        filepart,sep,anchor=target.partition('#')
        dest=(p.parent/filepart).resolve()
        links_checked+=1
        if not dest.exists() and dest == ROOT/'validation-report.json':
            continue  # This report is produced by this validation run.
        if not dest.exists(): errors.append(f'missing link: {p.relative_to(ROOT)} -> {target}')
        elif anchor.startswith(('go-','gex-','gdx-')) and dest.suffix=='.md':
            headings=[h.strip().lower() for h in re.findall(r'^## (.+)$',dest.read_text(),re.M)]
            if anchor not in headings: errors.append(f'missing task anchor: {target}')
report={
    'kind':'planning-artifact validation; not runtime tests',
    'design_revision':2,
    'date':'2026-10-07',
    'baseline_tasks':len(base_ids), 'mapped_tasks':len(mapped),
    'additional_go_tasks':len(tasks)-len(mapped),'total_open_tasks':len(tasks),
    'initial_go_specific_tasks':48,'new_deep_tasks':len(new_tasks),'implementation_dossiers':14,
    'source_records':len(sources),'recorded_queries':json.loads((ROOT/'research/search-log.json').read_text())['recorded_query_count'],
    'markdown_files':len(list(ROOT.rglob('*.md'))),'local_links_checked':links_checked,
    'entry_prerequisite_graph_acyclic':not any('cycle' in e for e in errors),
    'errors':errors,'result':'pass' if not errors else 'fail',
    'implementation_compiled':False,'dependencies_installed':False,'benchmarks_run':False,
}
(ROOT/'validation-report.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
raise SystemExit(bool(errors))
