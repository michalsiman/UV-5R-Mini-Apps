// Builds a user app as the site's "Make an app" page does (web/lib/userapp.js), but with the native pi32v2-llvm
// release instead of llvm.wasm, for the run slot of a radio with a shelf.
//   node nbuild.mjs <Open-UV5R-Mini checkout> <pi32v2-llvm> <app.c> <out.bin>
import { readFileSync, writeFileSync, mkdirSync, readdirSync, statSync, rmSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { dirname, join, resolve } from 'node:path';
export async function buildNative(repo, llvm, code) {
const here = process.cwd();
const { buildUser, complaints } = await import(join(repo, 'web/lib/userapp.js'));
const { sourcesOf } = await import(join(repo, 'web/lib/appfiles.js'));
const { BUILTINS, SDK_LIBS } = await import(join(repo, 'web/lib/plan.js'));
const { layoutOf } = await import(join(repo, 'web/lib/patch.js'));
process.chdir(repo);
const files = {};
const walk = d => { for (const n of readdirSync(d)) { const p = `${d}/${n}`; if (statSync(p).isDirectory()) walk(p); else if (/\.(c|h|S|s|ld|inc|mk)$/.test(n)) files[p] = readFileSync(p, 'utf8').replace(/\r/g, ''); } };
walk('src');
for (const n of readdirSync('.')) if (n === 'Makefile' || n.endsWith('.mk')) files[n] = readFileSync(n, 'utf8').replace(/\r/g, '');
const work = join(process.env.TMPDIR || '/tmp', 'kiss-nbuild');
rmSync(work, { recursive: true, force: true });
const put = (p, d) => { const f = join(work, p); mkdirSync(dirname(f), { recursive: true }); writeFileSync(f, d); };
for (const [p, d] of Object.entries({ ...files, ...sourcesOf(code) })) put(p, d);
for (const l of SDK_LIBS) put(l, '');
const fix = a => a.startsWith('/tc/') ? join(llvm, a.slice(4)) : a.startsWith('/') && !a.startsWith(work) ? join(work, a) : a;
const run = (tool, args) => { const r = spawnSync(join(llvm, 'bin', tool), args.map(fix), { cwd: work, encoding: 'utf8' });
  return { code: r.status, log: (r.stdout + r.stderr).split('\n').filter(Boolean) }; };
const compile = async job => { mkdirSync(join(work, dirname(job.obj)), { recursive: true });
  const r = run('clang', ['-fno-color-diagnostics', ...job.args]);
  return { code: r.code, log: r.log, obj: r.code === 0 ? readFileSync(join(work, job.obj)) : null }; };
const link = async (plan, objs) => { for (const [p, d] of Object.entries(objs)) put(p, d);
  const log = [];
  for (const st of plan.after) { const o = st.args.indexOf('-o'), to = o >= 0 ? st.args[o + 1] : st.args.at(-1);
    mkdirSync(dirname(join(work, fix(to).replace(work, ''))), { recursive: true });
    const r = run(st.tool, st.args); log.push(...r.log); if (r.code) return { code: r.code, log }; }
  const o = plan.output.replace(/^\//, '');
  return { code: 0, log, bin: readFileSync(join(work, o)), ...(plan.elf ? { elf: readFileSync(join(work, plan.elf.replace(/^\//, ''))) } : {}) }; };
const log = [];
try {
  const L = layoutOf(+/#define MAP_LAYOUT\s+(\d+)u/.exec(files['src/module/map.h'] || '')?.[1]);
  const shelf = { run: L.run, len: 0x4000, free: 255, of: 255, max: 32, big: L.big, blen: 0xC000 };
  const m = await buildUser({ files, code, have: { mods: [], ext: [], all: [], shelf }, log: l => log.push(l), compile, link });
  return { m, log, complaints: complaints(log) };
} catch (e) { return { err: e.message, log }; } finally { process.chdir(here); }
}
if (import.meta.url === `file://${process.argv[1]}`) {
  const [repo, llvm, appPath, out] = process.argv.slice(2).map(p => resolve(p));
  const r = await buildNative(repo, llvm, readFileSync(appPath, 'utf8'));
  console.log(r.log.join('\n'));
  if (!r.m) { console.log('ERROR', r.err || 'needs something this system has not'); process.exit(1); }
  writeFileSync(out, r.m.data);
  console.log(`built ${r.m.name}: ${r.m.size} bytes, id ${r.m.id}, at 0x${r.m.at.toString(16)}; complaints: ${r.complaints.length}`);
}
