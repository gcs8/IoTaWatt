#include "liveLogs.h"
/*
  IotaLog - Library for IoTaLog energy monitor
  Created by Bob Lemaire
*/
#ifdef IOTAWATT_HOST_TEST
#include "host_iotawatt.h"           // host unit tests (Firmware/test/shim)
#include "IotaLog.h"
using std::isfinite;
#else
#include "IotaWatt.h"
#endif
#include "settings.h"

// Both the 32-byte integration records and 256-byte datalog records start here.
struct LogHeader {
	uint32_t key;
	int32_t serial;
	double hours;                    // sumPositive in an integration record

	bool valid(uint32_t interval) const {
		return key && key % interval == 0 && serial >= 0 && isfinite(hours) && hours >= 0;
	}
};

// begin() scans a file it can't read every 55 s. Every twelfth scan is thorough.
// If two of them end at the same record, up to 32 sectors of newer ones are gone,
// and the first write clears them.
// It sets History aside after 31 minutes, and Current after 35. A failed repair
// leaves Current only four more scans, and History alone.
static constexpr uint8_t tailScan = 12, deadScan = 36, lastScan = 40;
static constexpr uint8_t heldScans = 60; // of damaged totals, one a minute

// The two datalogs own their tables only while open. No implicit sharing
// between handles, even when two paths, sizes and cluster numbers match.
IotaLog::DatalogIndex IotaLog::_tables[2];

void IotaLog::invalidate(){
	_stride = _count = 0;
	_writerSaved = false;
	_cursorTrusted = false;
}

int IotaLog::ioError(){
	invalidate();
	return IO_ERROR;
}

// At an exact cluster boundary SdFat's cursor belongs to the PRECEDING
// cluster. Save only observed fspos_t values at k * stride. Growth past
// the table doubles the stride by retaining every second observation.
void IotaLog::remember(){
	uint32_t here = IotaFile.curPosition();
	if(here / _stride != _count + 1u || here % _stride) return;
	fspos_t cursor;
	IotaFile.fgetpos(&cursor);
	checkpoint(_count++) = cursor.cluster;
	if(_count == slotCount()){
		_count /= 2;
		for(uint32_t i = 0; i < _count; ++i) checkpoint(i) = checkpoint(2*i + 1);
		_stride *= 2;
	}
}

// Cooperate on *all* long seeks, including recovery's mandatory tail probe.
// Harvest that walk instead of adding a boot scan.
bool IotaLog::seekTo(uint32_t pos){
	if(!_cursorTrusted){
		// seekSet(0) is a no-op if a failed read at byte zero advanced
		// just the cluster. Restore the actual opening cursor instead.
		IotaFile.fsetpos(&_origin);
		_cursorTrusted = true;
	}
	if(!_stride){
		uint32_t slots = slotCount();
		_stride = (IotaFile.fileSize() / _clusterBytes / slots + 1) * _clusterBytes;
	}
	// A stale offset must not become a checkpoint, even on an intermediate
	// seek. curPosition() is a field access, not an extra card transfer.
	auto seek = [this](uint32_t offset){
		return IotaFile.seekSet(offset) && IotaFile.curPosition() == offset;
	};
	if(!pos) return seek(0);
	uint32_t here = IotaFile.curPosition();
	uint32_t target = (pos - 1) / _clusterBytes;
	uint32_t current = here ? (here - 1) / _clusterBytes : 0;
	if(current == target && here / _stride <= _count){
		if(!seek(pos)) return false;
		remember();
		return true;
	}

	// A checkpoint can beat a long forward walk too (e.g. anchor -> now).
	uint32_t k = min(uint32_t(_count), pos / _stride);
	if(current > target || here < k * _stride || here / _stride > _count){
		here = k * _stride;
		if(k){
			fspos_t cursor;
			cursor.position = here;
			cursor.cluster = checkpoint(k - 1);
			IotaFile.fsetpos(&cursor);
#ifdef IOTAWATT_HOST_TEST
			++_stats.restores;
#endif
		} else if(!seek(0)) return false;
		current = here ? (here - 1) / _clusterBytes : 0;
	}
#ifdef IOTAWATT_HOST_TEST
	_stats.lastLinks = target - current;
#endif
	uint32_t start = millis(), slice = current;
	while(here < pos){
		// Check elapsed time at most eight links apart. Neither seekSet
		// nor a single card operation is preemptible. Keep offsets 32-bit
		// even on a nearly 4 GiB volume by comparing before multiplying.
		uint32_t stop = min(current + 8, slice + 64);
		uint32_t next = target > stop ? (stop + 1) * _clusterBytes : pos;
		if(next / _stride > _count) next = (_count + 1) * _stride;
		if(!seek(next)) return false;
		here = next;
		remember();
		current = (here - 1) / _clusterBytes;
		if(current - slice >= 64 || millis() - start >= 4){
#ifdef IOTAWATT_HOST_TEST
			++_stats.slices;
#endif
			yield();
			slice = current;
			start = millis();
		}
	}
	return true;
}

bool IotaLog::readAt(uint32_t pos, void* data, uint16_t size){
#ifdef IOTAWATT_HOST_TEST
	_stats.lastLinks = 0;
#endif
	// A partial overwrite can leave a plausible header on an old payload.
	if(_partial && pos == position(_firstSerial, _capacity)) return false;
	if(!LogIO::check(LogIO::Seek, seekTo(pos)) ||
	   !LogIO::check(LogIO::Read, IotaFile.read((uint8_t*)data, size) == size)){
		// A sector error can leave the live cluster one ahead of the byte
		// position, but cannot change the chain. Keep observed checkpoints
		// so probing the next hole costs at most a stride on an indexed log.
		_cursorTrusted = _writerSaved = false;
		_unread = true;
		SdMedia::settle();
		return false;
	}
#ifdef IOTAWATT_HOST_TEST
	if(pos) _stats.lastLinks += (pos + size - 1) / _clusterBytes - (pos - 1) / _clusterBytes;
#endif
	remember();
	return true;
}

// SDFS.rename alone is not a no-clobber contract on every filesystem.
bool IotaLog::quarantine(const char* path, const char* backup){
    return backup && *backup && !SdMedia::exists(backup) && LogIO::check(LogIO::Rename, SdMedia::rename(path, backup));
}

int IotaLog::begin(const __FlashStringHelper* path, bool* quarantined, OpenPolicy policy){
	char buf[32];
	strncpy_P(buf, reinterpret_cast<PGM_P>(path), sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	return begin(buf, quarantined, policy);
}

bool IotaLog::saveDamaged(const char* path, bool operatorReset){
	char suffix[21];
	snprintf_P(suffix, sizeof suffix, PSTR(".damaged-%u"), unsigned(localTime()));
	String backup;
	if(!backup.concat(path) || !backup.concat(suffix) || !quarantine(path, backup.c_str())) return false;
	if(operatorReset) log("Integration reset by admin: saved as %s", backup.c_str());
	else log("IotaLog: damaged log saved as %s", backup.c_str());
	return true;
}

// Inspect the card *before* appending our own restart. A missing file is
// never an upgrade signal. Require the last recorded boot to identify the
// upstream 02 series and start dataLog. Bound the search even on old cards
// whose message file never rotated. Unknown, partial or stale evidence loses
// the import opportunity, not the normal recovery path.
bool IotaLog::upstreamCard(){
#ifdef IOTAWATT_XFER
	if(Xfer::imported) return false;
#endif
	if(SdMedia::exists(F("/iotawatt/config.a")) || SdMedia::exists(F("/iotawatt/config.b")) ||
	   SdMedia::exists(F("/iotawatt/config.log")) || !SdMedia::exists(F(IOTA_CURRENT_LOG_PATH))) return false;
	SdMedia::Stream file = SdMedia::open(F(IOTA_MESSAGE_LOG_PATH));
	if(!file || file.isDirectory()) return false;
	uint32_t left = min(uint32_t(file.size()), 8192u);
	if(!left || !file.seek(file.size() - left)) return false;
	bool restart = false, upstream = false, started = false;
	char line[112];
	size_t len = 0;
	while(left){
		uint8_t buf[128];
		size_t n = min(left, uint32_t(sizeof buf));
		if(file.read(buf, n) != int(n)) return false;
		left -= n;
		for(size_t i = 0; i < n; ++i){
			if(!buf[i]) return false;
			if(buf[i] != '\n'){
				if(len < sizeof line) line[len++] = buf[i];
				continue;
			}
			if(len < sizeof line){
				line[len] = 0;
				if(!strcmp_P(line, PSTR("** Restart **\r"))){
					restart = true;
					upstream = started = false;
				} else if(restart && !upstream && strstr_P(line, PSTR("IoTaWatt "))){
					const char* v = strstr_P(line, PSTR(", Firmware version 02_"));
					if(v) v += sizeof(", Firmware version 02_") - 1;
					auto digit = [](char c){ return c >= '0' && c <= '9'; };
					upstream = v && strlen(v) == 6 && digit(v[0]) && digit(v[1]) &&
						v[2] == '_' && digit(v[3]) && digit(v[4]) && v[5] == '\r';
					started = false;
				} else if(upstream && strstr_P(line, PSTR("dataLog: service started.\r"))) started = true;
			}
			len = 0;
		}
		yield();
	}
	return !len && started;
}

// Keep config.log in the web-protected config.* namespace, even when spent.
// The config slots consume the upgrade even if this receipt is later lost.
// A nonzero origin belongs only to the imported chain, never its replacement.
struct CurrentFormat {
	static constexpr uint32_t Magic = 0x314c5749; // IWL1
	uint32_t magic, sector, base, crc;
	uint32_t checksum() const { return ~Settings::crc32(~0u, this, offsetof(CurrentFormat, crc)); }
};

static bool usableReceipt(SdMedia::Fat& file){
	// SdFat denies write access to directories and FAT read-only files.
	// Never trust an origin we cannot retire, even with a matching sector.
	return !file.isDir() && !file.isReadOnly() && file.fileSize() == sizeof(CurrentFormat);
}

// The initial read-only open can legitimately miss on a new card. Count
// failures creating the receipt or accessing it once known to exist.
static bool readReceipt(SdMedia::Fat& file, CurrentFormat& fmt){
	return LogIO::check(LogIO::Read, file.read((uint8_t*)&fmt, sizeof fmt) == sizeof fmt);
}

static bool writeReceipt(SdMedia::Fat& file, const CurrentFormat& fmt){
	return LogIO::check(LogIO::Write, file.write((const uint8_t*)&fmt, sizeof fmt) == sizeof fmt) &&
	       LogIO::check(LogIO::Sync, file.sync());
}

// Only retire after a successful move or unlink: a failed rotation must
// leave the imported log readable. Keep the marker in place so its name
// still blocks another import, even if the first cluster is reused.
static bool clearOrigin(SdMedia::Fat& file, const char* path){
	CurrentFormat fmt{};
	if(!usableReceipt(file)) return LogIO::check(LogIO::Close, file.close());
	bool ok = readReceipt(file, fmt);
	if(ok && fmt.magic == CurrentFormat::Magic && fmt.base && fmt.crc == fmt.checksum()){
		if(!LogIO::check(LogIO::Close, file.close()) || !LogIO::check(LogIO::Open, file.open(path, O_RDWR))) return false;
		Settings::NoTimestamp guard;
		fmt.base = 0;
		fmt.crc = fmt.checksum();
		ok = writeReceipt(file, fmt);
	}
	return LogIO::check(LogIO::Close, file.close()) && ok;
}

// Opening, quarantining, rotating and deleting Current must all address
// the receipt belonging to the selected pair, even before the log opens.
#ifdef IOTAWATT_LAB
static constexpr size_t receiptBytes = sizeof(LAB_DIR "/config.log");
#define LIVE_RECEIPT_P PSTR(LAB_DIR "/config.log")
#elif defined(IOTAWATT_XFER)
static constexpr size_t receiptBytes = sizeof(IMPORT_RECEIPT);
#define LIVE_RECEIPT_P (Xfer::imported ? PSTR(IMPORT_RECEIPT) : PSTR("/iotawatt/config.log"))
#else
static constexpr size_t receiptBytes = 24;
#define LIVE_RECEIPT_P PSTR("/iotawatt/config.log")
#endif

bool IotaLog::retireCurrent(){
	char path[receiptBytes];
	strcpy_P(path, LIVE_RECEIPT_P);
	SdMedia::Fat file;
	if(file.open(path, O_RDONLY)) return clearOrigin(file, path);
	return LogIO::check(LogIO::Open, file.open(path, O_RDWR | O_CREAT | O_EXCL)) &&
	       LogIO::check(LogIO::Close, file.close());
}

int IotaLog::openCurrent(){
	int rc = recover();
	// Only a failed initial scan can retry the handoff. Once we touch the
	// receipt, even a failed write or verification must not rearm inference.
	bool upstream = _upstream;
	if(rc == IO_ERROR && upstream) return rc;
	if(!SdMedia::blocked) _upstream = false;
	char path[receiptBytes];
	strcpy_P(path, LIVE_RECEIPT_P);
	SdMedia::Fat file;
	uint32_t sector = IotaFile.firstSector();
	CurrentFormat fmt{};
	if(file.open(path, O_RDONLY)){
		// Also cover a cut after removal or creation but before retirement.
		// No replacement may receive its first write with a live old map.
		// If it can't be read, go on without it after 10 minutes. Its log is still
		// on the card, so a new one can't start in the sector it names.
		if(!_physicalSize && !SdMedia::blocked) return clearOrigin(file, path) || _openFailures >= tailScan ? OK : IO_ERROR;
		// Ordinary recovery always wins, including after cluster reuse.
		bool mapped = rc && sector && usableReceipt(file) &&
			readReceipt(file, fmt) && fmt.magic == CurrentFormat::Magic &&
			fmt.crc == fmt.checksum() && fmt.sector == sector && fmt.base && fmt.base <= INT32_MAX;
		if(!LogIO::check(LogIO::Close, file.close()) || !mapped) return rc;
		_serialBase = fmt.base;
		return recover(); // fixed coordinates, no inference
	}
	if(SdMedia::blocked || rc == IO_ERROR) return rc;
	// A failed read/open is not permission to import. Exclusive create
	// also rules out a marker that was present but could not be opened.
	if(!LogIO::check(LogIO::Open, file.open(path, O_RDWR | O_CREAT | O_EXCL))) return _physicalSize ? rc : IO_ERROR;
#ifdef IOTAWATT_LAB
	upstream = false;
#elif defined(IOTAWATT_XFER)
	// Explicit activation is the one-time handoff for a staged upstream
	// pair. Only an exclusive create of its own receipt may arm inference.
	upstream |= Xfer::imported;
#endif
	if(upstream && sector) rc = importCurrent(rc);
	fmt = {CurrentFormat::Magic, sector, rc == OK ? _serialBase : 0, 0};
	fmt.crc = fmt.checksum();
	bool saved = writeReceipt(file, fmt);
	saved = LogIO::check(LogIO::Close, file.close()) && saved;
	if(rc == OK && _serialBase){
		// Never start writing in shifted coordinates without a durable map.
		CurrentFormat check{};
		if(!saved || !LogIO::check(LogIO::Open, file.open(path, O_RDONLY))) return IO_ERROR;
		bool match = file.fileSize() == sizeof check && readReceipt(file, check) &&
		             !memcmp(&fmt, &check, sizeof fmt);
		if(!LogIO::check(LogIO::Close, file.close()) || !match) return IO_ERROR;
	}
	return rc;
}

// Only on an upstream handoff. The ordinary scan has already had the
// opportunity to salvage a duplicated prefix. Inspect both complete sample
// windows and require zero preformat beyond the final upstream header.
int IotaLog::importCurrent(int ordinary){
	const uint32_t slots = _physicalSize / _recordSize, hour = 3600u / _interval;
	if(slots <= hour || _physicalSize % _recordSize) return ordinary;
	uint32_t high = 0, low = 0, end = 0;
	for(uint32_t i = 0; i < slots; ++i){
		if(i == 512u / _recordSize + 1) i = slots - 64;
		if(i % 16 == 0) yield();
		LogHeader rec;
		if(!readAt(i * _recordSize, &rec, sizeof rec)) return ordinary;
		if(!rec.key && !rec.serial && !rec.hours && i >= slots - 32) continue;
		if(i > slots - 32 && end != i) return ordinary;
		if(!rec.valid(_interval) || uint32_t(rec.serial) < i + hour) return ordinary;
		uint32_t lap = rec.serial - i;
		if(!i) high = low = lap;
		if(lap != low){
			if(lap > low || high != low) return ordinary;
			low = lap;
		}
		end = i + 1;
	}
	if(end <= hour || slots - end > 32) return ordinary;
	if(ordinary == OK){
		// With proven upstream provenance, reject the multi-lap divisor
		// ambiguity rather than silently shortening retention.
		if(high == low && high >= 2 * hour && slots - end > 2 &&
		   _capacity && _capacity < _maxFileSize / _recordSize) return CORRUPT;
		return OK;
	}
	if(high != low){
		if(high - low < end || high - low > slots) return CORRUPT;
	} else if(low >= end){
		// A stale truncated prefix is not a linear extension. Only the
		// configured full re-wrap can lose the split at a sub-day offset.
		if(end != slots || _physicalSize != _maxFileSize || end % (24 * hour)) return CORRUPT;
		low %= end;
		if(!low || low >= 24 * hour || low % hour) return CORRUPT;
	}
	_serialBase = low;
	return recover();
}

int IotaLog::begin(const char* path, bool* quarantined, OpenPolicy policy){
	if(SdMedia::blocked && policy != Repair) _preview = true; // serveReads may already have opened it
	if(_degraded) return CORRUPT;
	if(IotaFile) return _resync ? IO_ERROR : OK;
	if(_recordSize < sizeof(LogHeader) || _recordSize > sizeof(IotaLogRecord)) return CORRUPT;
	if(_capacity) _ring = true;
	if(!_path || strcmp(_path, path)) _openFailures = _ring = 0;
	// A scan of a bad file blocks for seconds. Integrations and upstream
	// handoffs have their own pace. A dead History only waits for a new card.
	const bool paced = _recordSize != 32 && !_upstream;
	const bool keep = policy != Repair;
	if(paced && _openFailures > 1 && millis() - _lastRetryMs < (_openFailures > deadScan && _interval == 60 ? 600000 : 55000)){
		if(_physicalSize && _openFailures < lastScan) _waiting = true; // also after a failed repair, before its first scan
		return IO_ERROR;
	}
	_waiting = false;
	delete[] _path;
	_path = charstar(path);
	_serialBase = _capacity = _firstKey = _lastKey = _firstSerial = _firstGood = 0;
	_lastSerial = -1;

	// SDFS.begin() selects SdFat's current volume. Use one handle, never O_TRUNC.
	const bool readOnly = SdMedia::blocked;
	bool create = !readOnly && policy != RequireTail && !SdMedia::exists(_path);
	if(create){
		String logPath = _path;
		if(logPath.lastIndexOf('/') > 0){
			String dir = logPath.substring(0, logPath.lastIndexOf('/'));
			// Finding the directory does not break a streak of failed file opens.
			if(!SdMedia::ensureLogDir(dir)){
				LogIO::check(LogIO::Open, false);
				return IO_ERROR;
			}
		}
	}
	const int mode = readOnly ? O_RDONLY : create ? O_RDWR | O_CREAT | O_EXCL : O_RDWR;
	if(!LogIO::check(LogIO::Open, IotaFile.open(_path, mode))) return IO_ERROR;
	_clusterBytes = SD.clusterSize();
	if(!LogIO::check(LogIO::Open, _clusterBytes != 0)){
		LogIO::check(LogIO::Close, IotaFile.close());
		return IO_ERROR;
	}
	auto initCursor = [this](){
		IotaFile.fgetpos(&_origin);
		if(_recordSize != sizeof(IotaLogRecord)) return;
		for(auto& index : _tables){
			if(index.claimed) continue;
			index.claimed = true;
			_index = &index;
			break;
		}
	};
	initCursor();
	_resync = _partial = _ackRecovered = _firstPending = false;
	const uint16_t tailAt = _tailAt;
	_retryFirst = -1;
	bool current = _recordSize == sizeof(IotaLogRecord) && _interval == 5 &&
	               !strcmp_P(path, reinterpret_cast<PGM_P>(LIVE_CURRENT_F));
	if(!current) _upstream = false;
	int rc = current ? openCurrent() : recover();
	// A read-only preview is not proof that the missing tail was empty.
	if(!rc && keep && _preview && _lost) rc = IO_ERROR;
	if(rc){
		// A rejected upstream divisor may have passed the ordinary scan.
		_serialBase = _capacity = _firstKey = _lastKey = _firstSerial = _firstGood = 0;
		_lastSerial = _retryFirst = -1;
		if(end() != OK) return IO_ERROR;
		if(SdMedia::blocked) return rc;
		if(rc == IO_ERROR){
			if(paced && !SdMedia::healthy()){
				_tailAt = tailAt;
				return rc;
			}
			_lastRetryMs = millis();
			if(_openFailures < UINT8_MAX) ++_openFailures;
			const bool history = _recordSize != 32 && !current;
			_waiting = keep || _openFailures < (_physicalSize ? lastScan : tailScan);
			if(keep || !_physicalSize || (history ? _openFailures != deadScan : _waiting)) return rc;
		}
		// A replacement History cannot tell an empty Current where to start. Wait an
		// hour for a repair or another card. Only scans of a working card count.
		if(keep && _damaged < heldScans){
			_openFailures = 0; // every sector could be read
			if((!_damaged || millis() - _lastRetryMs >= 55000) && SdMedia::healthy()){ ++_damaged; _lastRetryMs = millis(); }
			_waiting = true;
			return rc;
		}
		_upstream = false;
		if(!saveDamaged(_path)){
			// Try again at the next scan. Nothing holds off the watchdog now.
			if(rc == IO_ERROR || keep) return rc;
			_degraded = true;
			bool opened = LogIO::check(LogIO::Open, IotaFile.open(_path, O_RDONLY));
			if(opened) log("IotaLog: damaged %s, quarantine failed (read only)", _path);
			else log("IotaLog: damaged %s, quarantine failed (closed)", _path);
			return CORRUPT;
		}
		// Latch the move even if creating the replacement needs another tick.
		if(quarantined) *quarantined = true;
		_ring = false;
		_physicalSize = 0;
		if(current && !retireCurrent()) return IO_ERROR;
		if(!LogIO::check(LogIO::Open, IotaFile.open(_path, O_RDWR | O_CREAT | O_EXCL))) return IO_ERROR;
		initCursor();
	}
	if(!SdMedia::blocked){ // serving a read-only card proves nothing
		_preview = false;
		_openFailures = _damaged = 0;
		_lastRetryMs = millis();
	}
	_syncedKey = _lastKey;
	for(uint32_t i=0; i<_cacheSize; i++){
		_cacheKey[i] = _firstKey;
		_cacheSerial[i] = _firstGood;
	}
	return OK;
}

static constexpr uint32_t holeLimit = 64;
// Two 32 KiB clusters even for 32-byte records. Grow contiguous forward
// windows, not sparse strides: a short newer lap must not fall between probes.
static constexpr uint32_t probeLimit = 2048;

// Holes keep their serials. Only the key bound moves to the first readable slot.
int IotaLog::firstValid(uint32_t first, uint32_t last, uint32_t capacity, LogHeader& rec,
                        uint32_t minKey, uint32_t maxKey, uint32_t limit, int32_t* firstIO, bool live){
	bool readable = false;
	unsigned bad = 0;
	const uint32_t stop = min(last, first + limit);
	uint32_t next = stop + 1;
	for(uint32_t s = first; s <= stop; s++){
		if(s > first && (s - first) % 16 == 0) yield();
		// Don't permanently advance the oldest key past a transient error.
		uint32_t pos = position(s, capacity);
		if(!readAt(pos, &rec, sizeof(rec)) && (bad || !readAt(pos, &rec, sizeof(rec)))){
			if(_partial && pos == position(_firstSerial, _capacity)) continue;
			if(firstIO && *firstIO < 0) *firstIO = s;
			yield();
			// A writer passes one bad sector and leaves a longer run to the next calls.
			// A scan takes longer and longer steps. retryFirst() can go back.
			uint32_t rest = (512 - pos % 512) / _recordSize - 1;
			if(capacity) rest = min(rest, capacity - 1 - pos / _recordSize); // the ring can end inside a sector
			if(live) s += rest;
			else if(s < stop) s = min(s + rest + bad * (512 / _recordSize), stop - 1);
			bad = 2 * bad + 1;
			if(bad == 1 || !live) continue;
			if(!readAt(position(last, capacity), &rec, sizeof(rec))) return IO_ERROR;
			rec.serial = s + 1;
			rec.key = 0;
			return OK;
		}
		readable = true;
		if(!rec.valid(_interval) || uint32_t(rec.serial) != s || rec.key < minKey || rec.key > maxKey) continue;
		// A live writer requires strictly increasing integer seconds. Even
		// without assuming aligned writes, each later serial needs a second.
		// Recovery has no independently known tail key.
		if(live && maxKey - rec.key < last - s) continue;
		if(live || !bad) return OK;
		next = s;
		break;
	}
	if(!readable) return IO_ERROR;
	if(!live && bad){
		// The steps may have passed readable records behind an unreadable run.
		if(next > stop) rec.key = maxKey + 1;
		bool found = next <= stop;
		LogHeader older;
		for(uint32_t s = min(next, stop); s > first; found = true){
			if(!readAt(position(--s, capacity), &older, sizeof(older)) || !older.valid(_interval) ||
			   uint32_t(older.serial) != s || older.key < minKey || older.key >= rec.key) break;
			rec = older;
			if(s % 16 == 0) yield();
		}
		if(found) return OK;
	}
	// Continue a long run on the next write. The old key is still a lower bound.
	rec.serial = first + limit + 1;
	rec.key = 0;
	return OK;
}

// Called only by the datalog service. A failed card read can block for
// hundreds of milliseconds; never multiply that cost by query rows.
void IotaLog::maintenance(){
	for(auto p = _logs; p; p = p->_next){
		if(p->_retryFirst < 0 || p->_firstPending || !p->isOpen() || p->_openFailures > 1) continue; // begin() counts its scans
		if(uint32_t(millis() - p->_lastRetryMs) < 60000) continue;
		p->retryFirst();
		p->_lastRetryMs = millis();
		yield();
	}
}

// Stop at the first I/O error. Skip proven damage in bounded batches and
// check the known good bound before publishing any earlier record.
void IotaLog::retryFirst(){
	LogHeader first, bound;
	bool checked = false;
	for(unsigned i = 0; _retryFirst < _firstGood; ++i, ++_retryFirst){
		if(i == 16 || !readAt(position(_retryFirst, _capacity), &first, sizeof(first))) return;
		if(!first.valid(_interval) || first.serial != _retryFirst || first.key >= _firstKey) continue;
		if(!checked){
			if(!readAt(position(_firstGood, _capacity), &bound, sizeof(bound))) return;
			if(!bound.valid(_interval) || bound.serial != _firstGood || bound.key != _firstKey) break;
			checked = true;
		}
		if(first.hours > bound.hours) continue;
		_firstGood = _retryFirst;
		_firstKey = first.key;
		break;
	}
	_retryFirst = -1;
}

// Fault model: (A) power loss with SdFat's single dirty sector: recover the
// exact surviving records after a torn 512-byte write head and unsynced tail.
// (B) Other damage (zeroed sectors/clusters or garbage): recover correctly or
// quarantine, never guess the bounds or serve a rejected slot. The legacy
// format has no checksum to distinguish plausible forged data from samples.
int IotaLog::recover(){
	_unread = false;
	int rc = scan();
	// A slot that can't be read is no proof of damage. Integrations can be rebuilt.
	return rc == CORRUPT && _unread && _recordSize != 32 ? IO_ERROR : rc;
}

int IotaLog::scan(){
	invalidate();
	_lost = 0;
	_physicalSize = IotaFile.fileSize();
	if(!_physicalSize) return OK;
	const uint32_t slots = _physicalSize / _recordSize;
	const uint32_t sector = 512u / _recordSize;
	const uint32_t tail = slots > 64 ? slots - 64 : 0;
	const uint32_t minimum = max(3600u / _interval, tail + 1);
	LogHeader rec, newest{}, first;
	// Records carry cumulative totals. An I/O error beyond the newest confirmed
	// header could hide a *later* one. Don't turn it into free space. Let
	// begin() enforce the retry budget. Its short scans only look for success.
	const bool thorough = !_resync && _openFailures % tailScan == 1 && _openFailures < deadScan;
	const bool strict = _recordSize == 32 || (!SdMedia::blocked && !thorough);
	constexpr uint32_t shortScan = 16;
	uint32_t failed = 0, run = 0, prefix = 0;
	bool tailIO = false, readable = false;
	// A failed read can take 300 ms. Leave out the rest of its sector, and take
	// longer and longer steps through a run of them. Not where the last scan has
	// to find every readable record. Short scans stop after 16.
	auto skip = [&](uint32_t i, bool every) -> uint32_t {
		yield();
		++failed;
		i |= sector - 1;
		if(every) run = 0;
		else { i += run * sector; run = min(2 * run + 1, probeLimit); }
		return i;
	};
	// readAt deliberately rejects a known short overwrite of the oldest
	// slot. That hole must not prevent the pending writer from reconciling.
	const uint32_t partialSlot = _partial ? position(_firstSerial, _capacity) / _recordSize : slots;

	// In an upstream Current ring a missed overwrite can leave the previous
	// lap in place. It passes serial % capacity, but a newer right neighbour
	// proves this isn't the wrap. Don't apply full-ring coordinates to an
	// imported origin or assume a preformatted file has no padding.
	const bool current = _recordSize == sizeof(IotaLogRecord) && _interval == 5 && !_serialBase;
	auto lapAt = [&](uint32_t i) -> uint32_t {
		LogHeader next;
		if(i >= slots || !readAt(i * _recordSize, &next, sizeof next) ||
		   !next.valid(_interval) || uint32_t(next.serial) < i) return UINT32_MAX;
		return next.serial - i;
	};

	// In physical order, serial - slot is constant or drops by exactly one
	// lap. Sample both ends, including a sector past a possibly torn slot 0.
	uint32_t high = 0, low = 0, split = 0, seen = 0, end = 0;
	uint32_t window = 64, stop = slots;
	const uint32_t head = sector + 1;
	for(uint32_t i = 0; ; i++){
		if(i >= stop){
			if(!seen || !high) break;
			// Empty EOF window: look for the older lap in preceding blocks.
			if(end > slots - min(slots, window) || window >= min(slots, probeLimit)) break;
			stop = slots - window;
			window = min(slots, window * 2);
			i = max(end, slots - window);
			if(i >= stop) break;
		}
		if(i >= head && i < tail && stop == slots){
			if(seen){ i = tail; run = 0; }
			else if(i >= probeLimit) return readable ? CORRUPT : IO_ERROR;
		}
		if(i % 16 == 0) yield();
		if(!readAt(i * _recordSize, &rec, sizeof(rec))){
			if(i == partialSlot) continue;
			i = min(skip(i, !strict && (i < 64 || i >= tail)), (i < tail ? tail : slots) - 1);
			if(i + 1 == tail) run = 0;
			if(strict && failed > shortScan) return IO_ERROR;
			if(!seen) prefix = i + 1;
			if(high == low) tailIO = true;
			continue;
		}
		run = 0;
		readable = true;
		if(!rec.valid(_interval) || uint32_t(rec.serial) < _serialBase + i) continue;
		uint32_t lap = rec.serial - _serialBase - i;
		// A serial that cannot address this slot under any possible capacity
		// is a hole, not evidence for a different lap.
		if(lap && lap != low){
			uint32_t r = max(minimum, i + 1);
			while(r <= slots && lap % r) r++;
			if(r > slots) continue;
		}
		if(current && (!seen || lap != low)){
			// Even a padded ring drops by at most slots. Repeated misses
			// can leave any older lap, including at the first readable slot.
			if(seen && high > slots && lap < high - slots) continue;
			uint32_t next = lapAt(i + 1);
			if(next != UINT32_MAX && next % slots == 0){
				if(next > lap) continue; // physical laps cannot rise
				if(lap % slots){
					// A foreign serial may fit a shorter padded ring. A genuine
					// drop must be a possible capacity with no data in padding.
					uint32_t drop = lap - next;
					if(drop > slots){
						// The neighbour itself may be several laps stale. Check
						// one slot further before discarding a one-slot new lap.
						uint32_t beyond = lapAt(i + 2);
						if(beyond > lap) continue;
						drop = lap - beyond;
					}
					if(drop && (drop < minimum || drop > slots || lap % drop)) continue;
					// One missing EOF record cannot prove the whole suffix is
					// padding. Check the proposed first unused slot as well.
					if(drop && drop < slots - 1){
						uint32_t boundary = lapAt(drop);
						if(boundary != UINT32_MAX && boundary % slots == 0) continue;
					}
					uint32_t eof = lapAt(slots - 1);
					if(eof != UINT32_MAX && eof % slots == 0) continue;
				}
			} else if(next != UINT32_MAX && next > lap){
				// In a padded ring require a common capacity before trusting
				// a rise: an arbitrary displaced neighbour is not proof.
				uint32_t r = max(minimum, i + 2);
				while(r < slots && (lap % r || next % r)) r++;
				if(r < slots) continue;
			}
		}
		end = i + 1;
		if(!seen) high = low = lap;
		seen++;
		if(lap != low){
			if(lap > low || high != low) return CORRUPT;
			low = lap;
			split = i;
		}
		if(lap == high){ newest = rec; tailIO = false; }
	}
	if(slots && !readable) return IO_ERROR;
	// A short linear integration file cannot hide a new lap. Allow for
	// preformat padding at capacity, or evidence of an existing ring.
	// Another setting may have fixed a smaller ring. An unreadable start can hide
	// its new lap. Treat it like an unreadable end, but not after a failed repair:
	// no thorough scan is left then, and the newest record can be read.
	const bool couldWrap = high || _capacity || _ring || slots + _preformat >= _maxFileSize / _recordSize ||
	                       (_recordSize != 32 && !_resync && (prefix > 64 || (current && _openFailures < deadScan)));
	const bool hidden = high == low && prefix && couldWrap && slots >= minimum;
	if(hidden && (strict || prefix + (tailIO ? slots - end : 0) > 64)) return IO_ERROR;
	if(strict && high && high == low && tailIO) return IO_ERROR;
	// An earlier probe can find a high-lap header and clear tailIO, but
	// it cannot prove the unreadable EOF window was empty.
	if(!seen || (end <= tail && high == low)) return failed ? IO_ERROR : CORRUPT;

	// A displacement can span multiple laps. Require a unique capacity
	// consistent with both runs and physical EOF, including any torn slots.
	uint32_t capacity = 0;
	if(high){
		// Two laps fix R by subtraction even when a whole cluster at EOF is gone.
		uint32_t limit = high == low && !tailIO ? min(slots, end + sector) : slots;
		for(; ; limit = min(slots, end + 64)){
			for(uint32_t r = max(minimum, end); r <= limit; r++){
				if(high % r || (high != low && high - low != r)) continue;
				if(capacity) return CORRUPT;
				capacity = r;
			}
			if(capacity || _recordSize == 32 || limit >= min(slots, end + 64)) break;
			// clearLost() can have left zeros at a ring's end, but nothing else.
			for(uint32_t i = end; i < min(slots, end + 64); i++)
				if(!readAt(i * _recordSize, &rec, sizeof(rec)) || rec.key | rec.serial) return CORRUPT;
		}
		if(!capacity || seen < 2) return CORRUPT;

		// Bound total lap probes, not each run: a long hole at the oldest
		// end must not make an otherwise unambiguous ring unrecoverable.
		uint32_t budget = 512;
		uint32_t lo = newest.serial - _serialBase - high + 1;
		while(lo < split){
			uint32_t mid = lo + (split - lo) / 2, i = mid;
			bool missed = false;
			for(; i < split; i++){
				if(!budget) return CORRUPT;
				budget--;
				if(i % 16 == 0) yield();
				if(!readAt(i * _recordSize, &rec, sizeof(rec))){
					if(i == partialSlot) continue;
					missed = true;
					i = min(skip(i, !strict), split - 1);
					if(strict && failed > shortScan) return IO_ERROR;
					continue;
				}
				run = 0;
				if(!rec.valid(_interval)) continue;
				if(uint32_t(rec.serial) == _serialBase + high + i) break;
				if(uint32_t(rec.serial) != _serialBase + low + i) continue;
				// Don't discard the entire newer suffix on one stale pivot.
				if(current && i + 1 < split){
					if(!budget) return CORRUPT;
					--budget;
					if(lapAt(i + 1) == high) continue;
				}
				break;
			}
			if(i == split || uint32_t(rec.serial) == _serialBase + low + i){
				// A proven older header rules out any failures to its right.
				tailIO = missed || (i == split && tailIO);
				split = mid;
			}
			else { newest = rec; lo = i + 1; }
			yield();
		}
	}

	if(_capacity && _capacity != capacity) return CORRUPT; // resync cannot change the ring
	uint32_t last = newest.serial, lost = 0;
	// Something after the newest header couldn't be read. Go on from there: any
	// record behind it counts. Never give up more than 32 sectors.
	if(tailIO){
		tailIO = false;
		for(uint32_t s = last + 1; ; s++){
			const uint32_t slot = position(s, capacity) / _recordSize;
			if(slot >= slots) break;
			if(!readAt(slot * _recordSize, &rec, sizeof(rec))){
				if(slot == partialSlot) continue;
				if(!SdMedia::blocked && (s - last > 64 || (strict && failed > shortScan))) return IO_ERROR;
				tailIO = true;
				s += min(skip(slot, true), (capacity ? capacity : slots) - 1) - slot;
				lost = s - last;
			}
			else if(rec.valid(_interval) && uint32_t(rec.serial) == s){
				newest = rec;
				last = s;
				tailIO = false;
				lost = 0;
			}
			// The lap before, or padding. A power cut while clearing leaves half a sector.
			else if(rec.valid(_interval) || s - last > 64 || (!(rec.key | rec.serial) && lapAt(slot + 1) != s - slot)) break;
		}
	}
	if(strict && tailIO) return IO_ERROR;
	uint32_t oldest = capacity ? last + 1 - capacity : _serialBase;
	int32_t firstIO = -1;
	if(int rc = firstValid(oldest, last, capacity, first, 1, newest.key - (oldest < last), probeLimit, &firstIO)) return rc;
	if(!first.key){
		if(uint32_t(first.serial) <= last) return CORRUPT;
		first = newest; // only survivor
	}
	if(uint32_t(first.serial) < last){
		// Only a check. Nothing to compare with in a long unreadable run.
		if(!firstValid(first.serial + 1, last, capacity, rec, 1, newest.key, holeLimit) && rec.key && first.hours > rec.hours) return CORRUPT;
	}
	uint32_t holes = 0, foreign = 0, prev = 0;
	bool previousGood = false, isolated = false;
	double prevHours = first.hours;
	for(uint32_t s = max(oldest, last > 63 ? last - 63 : 0u); s <= last; s++){
		if(s % 16 == 0) yield();
		bool ok = readAt(position(s, capacity), &rec, sizeof(rec));
		if(!ok){
			if(s == last) return IO_ERROR;
			previousGood = false;
			const uint32_t slot = position(s, capacity) / _recordSize;
			s = min(s + min(skip(slot, true), (capacity ? capacity : slots) - 1) - slot, last - 1);
			continue;
		}
		bool valid = rec.valid(_interval);
		if(!valid || uint32_t(rec.serial) != s){
			// A well-formed foreign header bracketed by the expected serials
			// is an isolated gap, not evidence of a torn tail sector.
			// At the left edge, verify the missing neighbour only on demand.
			if(current && capacity && valid && last - s == 63 && s > uint32_t(first.serial)){
				uint32_t slot = (s - 1) % capacity;
				LogHeader prior;
				previousGood = readAt(slot * _recordSize, &prior, sizeof prior) && prior.valid(_interval) &&
				               uint32_t(prior.serial) == s - 1 && prior.key >= first.key && prior.key <= newest.key;
			}
			isolated = current && capacity && previousGood && valid;
			previousGood = false;
			holes++;
			continue;
		}
		if(s < uint32_t(first.serial)){
			// A transient prefix failure may already have cleared.
			if(firstIO < 0 || rec.serial < firstIO || rec.key >= first.key) holes++;
			continue;
		}
		// History's hours can fall: Current may have given up what they came from.
		if(rec.key <= prev || rec.key < first.key || (s == last && _interval == 5 && rec.hours < prevHours)) return CORRUPT;
		if(isolated){
			// Alternating foreign and good records must not evade the budget.
			if(++foreign > 8) return CORRUPT;
			--holes;
		}
		isolated = false;
		previousGood = true;
		prev = rec.key;
		prevHours = rec.hours;
	}
	if(holes > sector || prev != newest.key) return CORRUPT;
	if((tailIO || hidden) && !SdMedia::blocked){
		// Newer records may be unreadable. Give up only what the thorough scan 11
		// minutes ago couldn't read either. After a ring's end comes its start.
		const bool same = _openFailures > tailScan && _tailAt == uint16_t(last);
		_tailAt = last;
		if(!same) return IO_ERROR;
		// Clearing fills up half a sector at the end. A scan must still see this record then.
		if(high == low && position(last, capacity) / _recordSize + 64 < (slots + sector - 1) / sector * sector) return IO_ERROR;
		if(hidden){
			const uint32_t wrap = wrapAt(capacity), left = wrap - 1 - position(last, wrap) / _recordSize;
			if(left <= 64 && left + prefix > 64) return IO_ERROR;
			if(left <= 64) lost = left + prefix; // else it hasn't come to the end yet
		}
		_lost = lost;
	}
	_capacity = capacity;
	_retryFirst = firstIO;
	_firstSerial = oldest;
	_firstPending = false;
	_firstGood = first.serial;
	_firstKey = first.key;
	_lastSerial = last;
	_lastKey = newest.key;
	// Count only sampled slots inside the log, never preformat beyond it.
	uint32_t sampled = min(tail, sector + 1) + (capacity ? capacity : last + 1 - _serialBase) - tail;
	if(holes || foreign || _unread || seen < sampled || slots - end > _preformat || _firstGood != _firstSerial || _physicalSize % _recordSize)
		log("IotaLog: salvaged %s through serial %d (foreign: %u)", _path, _lastSerial, foreign);
	return OK;
}

// Only damaged slots are skippable. Never turn a short read into a gap.
int IotaLog::readThrough(IotaLogRecord* rec, int32_t serial, int step){
	for(uint32_t i = 0; i <= holeLimit; i++){
		int rc = readRecord(rec, serial);
		if(rc != CORRUPT) return rc;
		if(i % 16 == 15) yield();
		if(step > 0 ? serial == _lastSerial : serial <= _firstGood) break;
		serial += step;
	}
	return CORRUPT;
}

int IotaLog::readKey(IotaLogRecord* callerRecord){
	if(int rc = reconcile()) return rc;
	if(_lastSerial < 0) return OUT_OF_RANGE;
	uint32_t key = callerRecord->UNIXtime - callerRecord->UNIXtime % _interval;
	uint32_t lowKey = _firstKey, highKey = _lastKey;
	int32_t lowSerial = _firstGood, highSerial = _lastSerial;
	if(_firstPending){
		LogHeader first;
		if(int rc = firstValid(lowSerial, highSerial, _capacity, first, lowKey + 1, highKey, probeLimit, &_retryFirst, true)) return rc;
		if(first.key){
			_firstPending = false;
			_firstGood = lowSerial = first.serial;
			_firstKey = lowKey = first.key;
		}
	}
	if(key < lowKey && lowSerial > _firstSerial) return OUT_OF_RANGE;
	for(uint32_t i=0; i<_cacheSize; i++){
		if(_cacheSerial[i] < lowSerial) continue;
		uint32_t cacheKey = _cacheKey[i];
		if(cacheKey > lowKey && cacheKey <= key){
			lowKey = cacheKey;
			lowSerial = _cacheSerial[i];
		}
		else if(cacheKey < highKey && cacheKey > key && cacheKey > _firstKey){
			highKey = cacheKey;
			highSerial = _cacheSerial[i];
		}
	}

	// Probe into a private record. Publish neither partial reads nor intermediate
	// search results, and relabel gaps only after checking the physical key.
	IotaLogRecord rec;
	bool interpolate = true;
	uint32_t budget = probeLimit; // total extra hole probes across the whole search
	while(key > lowKey && key < highKey && highSerial - lowSerial > 1){
		int32_t span = highSerial - lowSerial;
		uint32_t left = (key - lowKey) / _interval;
		uint32_t right = (highKey - key) / _interval;
		int32_t probe = lowSerial + span / 2;
		if(interpolate && left && left < uint32_t(span)) probe = lowSerial + left;
		else if(interpolate && right && right < uint32_t(span)) probe = highSerial - right;
		interpolate = false;  // after a miss, halve the remaining range on every probe
		// Grow forward windows inside the open interval. Each hole is visited
		// at most once: discard the entire probed gap on the next bisection.
		int32_t next = probe;
		int rc = readRecord(&rec, next++);
		for(uint32_t step = 1; rc == CORRUPT && next < highSerial; step *= 2){
			if(!budget) return CORRUPT;
			uint32_t count = min(min(step, budget), uint32_t(highSerial - next));
			while(count-- && rc == CORRUPT){
				if(--budget % 16 == 0) yield();
				rc = readRecord(&rec, next++);
			}
		}
		if(rc == CORRUPT){ highSerial = probe; rec.UNIXtime = 0; continue; }
		if(rc) return rc;
		if(rec.UNIXtime <= key){
			lowKey = rec.UNIXtime;
			lowSerial = rec.serial;
		}
		else {
			highKey = rec.UNIXtime;
			highSerial = probe;
		}
	}
	bool upper = key >= highKey;
	uint32_t physicalKey = upper ? highKey : lowKey;
	if(!physicalKey || rec.UNIXtime != physicalKey){
		int32_t serial = upper ? highSerial : lowSerial;
		int rc = readThrough(&rec, serial, -1);
		if(rc == CORRUPT && serial == _firstGood) rc = readThrough(&rec, serial, 1);
		if(rc) return rc;
	}
	if(int rc = publish(callerRecord, rec)) return rc;
	callerRecord->UNIXtime = key;
	return key > _lastKey || key < _firstKey ? OUT_OF_RANGE : OK;
}

int IotaLog::readNext(IotaLogRecord* callerRecord){
	if(int rc = reconcile()) return rc;
	if(callerRecord->serial >= _lastSerial) return OUT_OF_RANGE;
	IotaLogRecord rec;
	if(int rc = readThrough(&rec, callerRecord->serial + 1, 1)) return rc;
	return publish(callerRecord, rec);
}

int IotaLog::end(){
	invalidate();
	if(_index) _index->claimed = false;
	_index = nullptr;
	_degraded = false;
	_lost = 0;
	return LogIO::check(LogIO::Close, IotaFile.close()) ? OK : IO_ERROR;
}

boolean IotaLog::isOpen(){
	return IotaFile && !_degraded && !_resync;
}

uint32_t IotaLog::firstKey(){return _firstKey;}
int32_t IotaLog::firstSerial(){return _firstSerial;}
uint32_t IotaLog::lastKey(){return _lastKey;}
int32_t IotaLog::lastSerial(){return _lastSerial;}
uint32_t IotaLog::fileSize(){return _capacity ? _capacity * _recordSize : position(uint32_t(_lastSerial) + 1, 0);}
uint32_t IotaLog::interval(){return _interval;}

uint32_t IotaLog::setDays(uint32_t days){
	if(_capacity) return _capacity / (86400 / _interval);
		// 64-bit: days * 256 * 17280 overflows uint32 above ~970 days. Clamp to the largest
		// whole number of records a 32-bit file size/position can hold.
	uint64_t wanted = (uint64_t)days * _recordSize * (86400UL / _interval);
	uint64_t limit = (0xFFFFFFFFULL / _recordSize) * _recordSize;
	_maxFileSize = max(fileSize(), (uint32_t)min(wanted, limit));
	_maxFileSize = max(_maxFileSize, (uint32_t)(_recordSize * (3600UL / _interval)));
	return _maxFileSize / (_recordSize * (86400 / _interval));
}

int IotaLog::readRecord(IotaLogRecord* rec, int32_t serial){
	if(int rc = reconcile()) return rc;
	if(serial < _firstSerial || serial > _lastSerial) return OUT_OF_RANGE;
	if(serial < _firstGood) return CORRUPT;
	if(!readAt(position(serial, _capacity), rec, _recordSize)) return IO_ERROR;
	if(rec->serial != serial || rec->UNIXtime % _interval || rec->UNIXtime < _firstKey || rec->UNIXtime > _lastKey ||
	   !isfinite(rec->logHours) || rec->logHours < 0) return CORRUPT;
	return OK;
}

int IotaLog::publish(IotaLogRecord* callerRecord, const IotaLogRecord& rec){
	// An aligned key can still have changed since publication. Check here,
	// after hole searches, so a conflict cannot silently substitute a
	// neighbour. A pending gap has no established first endpoint yet.
	if((rec.serial == _firstGood && !_firstPending && rec.UNIXtime != _firstKey) ||
	   (rec.serial == _lastSerial && rec.UNIXtime != _lastKey)) return CORRUPT;
	memcpy(callerRecord, &rec, _recordSize);
	_cacheKey[_cacheWrap] = rec.UNIXtime;
	_cacheSerial[_cacheWrap] = rec.serial;
	_cacheWrap = (_cacheWrap + 1) % _cacheSize;
	return OK;
}

int IotaLog::readSerial(IotaLogRecord* callerRecord, int32_t serial){
	IotaLogRecord rec;
	if(int rc = readRecord(&rec, serial)) return rc;
	return publish(callerRecord, rec);
}

// History may need a baseline read before retrying a failed write.
int IotaLog::reconcile(){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(!LogIO::check(LogIO::Read, IotaFile.fileSize() >= _physicalSize)) return ioError();
	if(!_resync) return OK;
	invalidate();
	const uint32_t previous = _lastKey;
	if(!LogIO::check(LogIO::Sync, IotaFile.sync())) return IO_ERROR;
	if(int rc = recover()){ invalidate(); return rc; }
	for(uint32_t i=0; i<_cacheSize; i++) _cacheKey[i] = 0;
	_ackRecovered = _lastKey > previous;
	_verifyAck = false;
	_syncedKey = _lastKey;
	_resync = _partial = false;
	return OK;
}

// Write a whole sector. Only the card's own copy proves that it works again.
bool IotaLog::replace(uint32_t start, const uint8_t* data){
	uint8_t back[64];
	bool same = seekTo(start) && IotaFile.curPosition() == start && IotaFile.write(data, 512) == 512 && seekTo(start);
	for(uint32_t i = 0; same && i < 512; i += sizeof back)
		same = IotaFile.read(back, sizeof back) == int(sizeof back) && !memcmp(back, data + i, sizeof back);
	return same;
}

// Records begin() gave up must not come back behind newer ones. Before the first
// write put zeros over their sectors, the last one first. Whatever stops this, what
// is left is the next records in order, then zeros.
int IotaLog::clearLost(){
	std::unique_ptr<uint8_t[]> zeros(new (std::nothrow) uint8_t[512]());
	if(!zeros || !SdMedia::healthy()) return IO_ERROR;
	const uint32_t wrap = wrapAt(_capacity);
	for(; _lost; --_lost){
		yield();
		const uint32_t pos = position(_lastSerial + _lost, wrap);
		LogHeader rec;
		if(pos >= _physicalSize) continue;
		bool ok = readAt(pos, &rec, sizeof rec);
		if(!ok){
			if(!SdMedia::healthy()) return IO_ERROR; // the card, not the sector: go on here next time
			ok = readAt(pos, &rec, sizeof rec);
			if(!ok && !SdMedia::healthy()) return IO_ERROR;
		}
		if(ok){
			// A smaller ring's serial is lower than this slot's, but newer all the same.
			if(!rec.valid(_interval) || uint32_t(rec.serial) - _lastSerial - 1 >= _lost) continue;
			break; // it's back, and has newer totals: scan again
		}
		if(pos / 512 == position(_lastSerial, wrap) / 512) break;
		_openFailures = deadScan; // as in rewrite()
		if(!replace(pos - pos % 512, zeros.get())) break;
		_openFailures = 0;
	}
	if(_lost){
		end();
		return CLOSED;
	}
	_physicalSize = IotaFile.fileSize(); // it can have ended in the middle of a sector
	log("IotaLog: gave up unreadable records of %s after serial %d", _path, _lastSerial);
	return OK;
}

// SdFat reads a sector before it writes half of it. If this one can't be read,
// write all of it: a card usually repairs or remaps a sector that way. At its
// start the rest is padding, or a ring's oldest records, next in line.
int IotaLog::rewrite(const IotaLogRecord& rec, uint32_t pos, const IotaLogRecord* prior){
	const uint32_t offset = pos % 512, start = pos - offset;
	uint8_t back[8];
	_cursorTrusted = false; // the failed read may have entered the next cluster
	SdMedia::settle(); // or this read fails too, even if the sector is fine
	if(start >= _physicalSize || readAt(start + 8, back, 8)) return IO_ERROR; // + 8: not the slot _partial hides
	_resync = _partial = false; // nothing was written
	// The card can have been silent, not the sector unreadable. Ask again now that it
	// answers: never write over a sector that can be read.
	if(!SdMedia::healthy() || readAt(start + 8, back, 8) || !SdMedia::healthy()) return IO_ERROR;
	if(offset && !(prior && offset == _recordSize && prior->serial == _lastSerial)){ end(); return CLOSED; }
	std::unique_ptr<uint8_t[]> data(new (std::nothrow) uint8_t[512]());
	if(!data) return IO_ERROR;
	if(offset){
		memcpy(data.get(), prior, _recordSize);
		memcpy(data.get(), &_lastKey, sizeof _lastKey); // the logger may have relabelled its copy
	}
	memcpy(data.get() + offset, &rec, _recordSize);
	if(!seekTo(start) || IotaFile.curPosition() != start) return IO_ERROR;
	static bool logged;
	if(!logged) log("IotaLog: rewriting an unreadable sector of %s", _path);
	_resync = logged = true;
	_openFailures = deadScan; // even if the card refuses this and is remounted
	if(replace(start, data.get())){
		_openFailures = 0;
		return OK;
	}
	end();
	return CLOSED;
}

int IotaLog::write(IotaLogRecord* callerRecord, const IotaLogRecord* prior){
	if(SdMedia::blocked) return IO_ERROR;
	int status = reconcile();
	if(_ackRecovered && callerRecord->UNIXtime != _lastKey) _verifyAck = true;
	if(status) return status;
	if(_ackRecovered && callerRecord->UNIXtime == _lastKey){
		// An intervening rejected write must not cancel a genuine retry,
		// or let different totals claim its acknowledgement. Only this
		// delayed retry needs a read. The serial is assigned on success.
		if(_verifyAck){
			IotaLogRecord landed;
			if(int rc = readRecord(&landed, _lastSerial)) return rc;
			constexpr size_t payload = offsetof(IotaLogRecord, logHours);
			if(landed.UNIXtime != _lastKey || memcmp((const uint8_t*)&landed + payload,
			    (const uint8_t*)callerRecord + payload, _recordSize - payload)) return OUT_OF_RANGE;
		}
		_ackRecovered = false;
		callerRecord->serial = _lastSerial;
		return OK;
	}
	if(callerRecord->UNIXtime <= _lastKey) return OUT_OF_RANGE;
	if(_lastSerial == INT32_MAX) return CORRUPT;

	uint32_t serial = _lastSerial + 1;
	uint32_t capacity = _capacity;
	if(!capacity && fileSize() >= _maxFileSize) capacity = serial - _serialBase;
	uint32_t pos = position(serial, capacity);

	IotaLogRecord rec;
	memcpy(&rec, callerRecord, _recordSize);
	rec.serial = serial;
	if(_lost) if(int rc = clearLost()) return rc;
	if(!LogIO::check(LogIO::Seek, seekTo(pos) && IotaFile.curPosition() == pos)) return ioError();
	_resync = _partial = capacity != 0;
	bool syncDue;
	{
		// Suppress SdFat's directory-dirty timestamp only for complete records within
		// the published extent (including preformatted slots). A partial tail grows.
		Settings::NoTimestamp guard(pos <= _physicalSize && _recordSize <= _physicalSize - pos);
		if(!LogIO::check(LogIO::Write, IotaFile.write((uint8_t*)&rec, _recordSize) == _recordSize)){
			if(int rc = rewrite(rec, pos, prior)){ invalidate(); return rc; }
		}
		remember();
		_partial = false;
		if(!capacity && pos == _physicalSize && _preformat){
			// Padding is optional. Don't chain 12 programming waits on a slow card,
			// but finish the sector: growing by half of one writes it twice.
			const uint32_t start = millis();
			rec = IotaLogRecord();
			for(uint32_t i=0; i<_preformat && IotaFile.fileSize() < _maxFileSize; i++){
				if(IotaFile.curPosition() % 512 == 0 && uint32_t(millis()-start) >= 64) break;
				pos += _recordSize;
				// The preceding write acknowledged all bytes but left a stale cursor.
				if(!LogIO::check(LogIO::Write, IotaFile.curPosition() == pos)) return ioError();
				if(!LogIO::check(LogIO::Write, IotaFile.write((uint8_t*)&rec, _recordSize) == _recordSize)) return ioError();
				remember();
			}
		}

		syncDue = IotaFile.fileSize() > _physicalSize || callerRecord->UNIXtime - _syncedKey >= 60;
		if(_lastKey != _syncedKey) _resync = true;
		if(syncDue && !LogIO::check(LogIO::Sync, IotaFile.sync())) return ioError();
	}

	if(capacity){
		// Restore the writer position without walking the FAT back after the probe.
		uint32_t first = serial + 1 - capacity;
		fspos_t writer;
		IotaFile.fgetpos(&writer);
		_writerSaved = true;
		LogHeader oldest;
		uint32_t start = max(first, uint32_t(_firstGood));
		uint32_t minKey = _firstKey + (_firstPending || first > uint32_t(_firstGood));
		int32_t firstIO = -1;
		if(_retryFirst >= 0 && first < start) firstIO = max(int32_t(first), _retryFirst);
		int rc = firstValid(start, serial, capacity, oldest, minKey, callerRecord->UNIXtime, holeLimit, &firstIO, true);
		if(_writerSaved) IotaFile.fsetpos(&writer);
		_writerSaved = false;
		if(rc) return rc;
		_capacity = capacity;
		_firstSerial = first;
		_firstPending = !oldest.key;
		_retryFirst = firstIO;
		_firstGood = oldest.serial;
		if(oldest.key) _firstKey = oldest.key;
	}
	else if(!serial) _firstKey = callerRecord->UNIXtime;
	_physicalSize = IotaFile.fileSize();
	_lastKey = callerRecord->UNIXtime;
	callerRecord->serial = ++_lastSerial;
	if(syncDue) _syncedKey = _lastKey;
	_resync = _ackRecovered = false;
	return OK;
}
