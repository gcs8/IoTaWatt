"""setup.py SRC_FIRMWARE OUT: copy a firmware tree and add the model checker as test/mc.
Only the copy is instrumented: IotaLog::write() becomes write0() behind a wrapper
that tells the model what was acknowledged, and the shim's two logs get the
firmware's own padding (common.cpp: Current 32 slots, History 48; the shim has none)."""
import os, re, shutil, sys
from pathlib import Path
src = Path(sys.argv[1]); out = Path(sys.argv[2]); T = out / 'Firmware'; here = Path(__file__).resolve().parent
SDK = os.environ['MC_SDFAT']
shutil.rmtree(out, ignore_errors=True)
shutil.copytree(src, T, ignore=shutil.ignore_patterns('.pio', '.git', 'node_modules', '__pycache__'))
shutil.copytree(src.parent / 'SD', out / 'SD')          # the web UI, embedded at build time
if (src.parent / 'recovery').is_dir(): shutil.copytree(src.parent / 'recovery', out / 'recovery')
def sub(text, old, new):
    assert old in text, 'setup.py: anchor not found, adapt it: ' + old
    return text.replace(old, new, 1)

# the tree's own pre-scripts (web UI, sliced SD driver) with a stub PlatformIO env
gen = out / 'gen'; gen.mkdir()
class Env(dict):
    def subst(self, s): return s.replace('$BUILD_DIR', str(gen)).replace('$PROJECT_WORKSPACE_DIR', str(gen)).replace('$PROJECT_DIR', str(T))
    def Append(self, **k): pass
    def AddBuildMiddleware(self, *a): pass
for n in ('embed_webui.py', 'sd_slice.py', 'http_input.py'):
    f = T / 'scripts' / n
    if f.exists():
        exec(compile(f.read_text(), n, 'exec'), {'Import': lambda n: None, '__name__': 'x',
             'env': Env(PIOPLATFORM='native', CPPDEFINES=['IOTA_TEST_SDFAT'], CPPPATH=[SDK])})

d = T / 'test/mc'; d.mkdir(); t = T / 'test/test_sdfat_diff'
h = (t / 'real_sdfat.h').read_text(); c = (t / 'real_sdfat.cpp').read_text()
h = sub(h, "  bool readOnly = false;\n", "  bool readOnly = false;\n  int (*mcRead)(uint32_t s, uint8_t* dst) = nullptr;\n  int (*mcWrite)(uint32_t s, const uint8_t* src) = nullptr;\n")
if 'preallocate' not in h:
    h = sub(h, "  bool sync(int h);\n", "  bool sync(int h);\n  bool preallocate(int h, uint32_t bytes);\n")
    c = sub(c, "bool Card::sync(int h)", "bool Card::preallocate(int h, uint32_t n) { auto f = _i->at(h); return f && f->preAllocate(n); }\nbool Card::sync(int h)")
a = "    if(card->gate && !card->gate(false)) return false;\n"
c = sub(c, a, a + "    if(card->mcRead){ int r = card->mcRead(s,dst); if(r) return r > 0; }\n")
a = "    if(card->gate && !card->gate(true)) return false;\n"
c = sub(c, a, a + "    if(card->mcWrite){ int r = card->mcWrite(s,src); if(r > 0) return true; if(r < 0){ if(card->rejected) card->rejected(); return false; } }\n")
# which reads are directory or FAT reads of a rename or a new file: 1 all, 2 only the FAT's
h = sub(h, "  bool readOnly = false;\n", "  bool readOnly = false;\n  int meta = 0;\n")
c = sub(c, "struct Card::Impl {", "struct Meta { int& m; int was; Meta(int& m, int v) : m(m), was(m) { if(v) m = v; } ~Meta(){ m = was; } };\nstruct Card::Impl {")
for f, when in (('bool Card::exists(const char* p)', 'strstr(p,".damaged-") != nullptr'), ('bool Card::mkdir(const char* p)', '1'), ('bool Card::rename(const char* a, const char* b)', '1'),
                ('int Card::open(const char* path, int oflag)', '(oflag & O_CREAT) != 0'), ('int Card::openAt(int parent, const char* path, int oflag)', '(oflag & O_CREAT) != 0'), ('int Card::sdOpen(const char* path, bool write)', 'write'),
                ('size_t Card::write(int h, const void* b, size_t n)', '_i->at(h) && _i->at(h)->fileSize() < 32768 ? 2 : 0'), ('bool Card::sync(int h)', '_i->at(h) && _i->at(h)->fileSize() <= 32768')):
    c = sub(c, f + ' {', f + ' { Meta mark(meta, ' + when + ');')
(d / 'real_sdfat.h').write_text(h); (d / 'real_sdfat.cpp').write_text(c)
shutil.copy(t / 'scripted_spi.cpp', d)
r = (t / 'recovery_image.h').read_text()
i = r.index("static void seed(Reader& r, Disk& disk, double wh){")     # keep Disk and Reader, not the tests
(d / 'image.h').write_text('static void mcStart();\n' + sub(r[:i], 'static void startSDServices(bool){}', 'static void startSDServices(bool){ mcStart(); }') + "}\n")

f = T / 'IotaWatt/IotaLog.cpp'; s = f.read_text()
m = re.search(r'^int IotaLog::write\(([^)]*)\)\{', s, re.M); assert m, 'IotaLog::write not found'
args = m[1]; names = ','.join(re.search(r'(\w+)\s*$', x)[1] for x in args.split(',')); first = names.split(',')[0]
f.write_text(s.replace(m[0], m[0].replace('::write(', '::write0('), 1))
f = T / 'IotaWatt/IotaLog.h'; s = f.read_text()
s, n = re.subn(r'^(\s*)int write ?\(IotaLogRecord', lambda x: x[1] + 'int write0(' + args + ');\n' + x[0].lstrip('\n'), s, count=1, flags=re.M); assert n
gap = '#define MC_GAP 1\n' if re.search(r'\b_gap\b', s) else ''
f.write_text(s)
f = T / 'test/shim/host_uploader_deps.h'; s = f.read_text()
s = sub(s, 'inline IotaLog   Current_log;', 'inline IotaLog   Current_log(256, 5, 365, 32);')
s, n = re.subn(r'inline IotaLog   History_log\(256, 60, \d+, \d+\);', 'inline IotaLog   History_log(256, 60, 3652, 48);', s); assert n == 1
f.write_text(s)
m = (t / 'test_main.cpp').read_text()
wrap = 'int IotaLog::write(%s){ MC::before(this,%s); int rc = write0(%s); MC::seen(this,%s,rc); return rc; }' % (args, first, names, first)
(d / 'mc.cpp').write_text(m[:m.index('void setUp')] + 'void setUp(void){}\nvoid tearDown(void){}\nstatic const uint32_t Clusters = 65600;\n#include "image.h"\n'
    + gap + '#define MC_WRAPPER ' + wrap + '\n#include "%s"\n' % (here / 'mc.inc'))
