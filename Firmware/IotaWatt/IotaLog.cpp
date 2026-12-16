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

// Both the 32-byte integration records and 256-byte datalog records start here.
struct LogHeader {
	uint32_t key;
	int32_t serial;
	double hours;                    // sumPositive in an integration record

	bool valid(uint32_t interval) const {
		return key && key % interval == 0 && serial >= 0 && isfinite(hours) && hours >= 0;
	}
};

// Outages put no upper bound on a gap. But each intervening serial
// consumed at least one interval, even if its record is now unreadable.
static bool fits(uint32_t earlier, uint32_t later, uint32_t steps, uint32_t interval){
	return later >= earlier && (later - earlier) / interval >= steps;
}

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
	if(!pos) return IotaFile.seekSet(0);
	uint32_t here = IotaFile.curPosition();
	uint32_t target = (pos - 1) / _clusterBytes;
	uint32_t current = here ? (here - 1) / _clusterBytes : 0;
	if(current == target && here / _stride <= _count){
		if(!IotaFile.seekSet(pos)) return false;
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
		} else if(!IotaFile.seekSet(0)) return false;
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
		if(!IotaFile.seekSet(next)) return false;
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
	if(!seekTo(pos) || IotaFile.read((uint8_t*)data, size) != size){
		// A sector error can leave the live cluster one ahead of the byte
		// position, but cannot change the chain. Keep observed checkpoints
		// so probing the next hole costs at most a stride on an indexed log.
		_cursorTrusted = _writerSaved = false;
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
    return backup && *backup && !SD.exists(backup) && SDFS.rename(path, backup);
}

int IotaLog::begin(const __FlashStringHelper* path){
	char buf[32];
	strncpy_P(buf, reinterpret_cast<PGM_P>(path), sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	return begin(buf);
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

int IotaLog::begin(const char* path, bool* quarantined){
	if(_degraded) return CORRUPT;
	if(IotaFile) return _resync ? IO_ERROR : OK;
	if(_recordSize < sizeof(LogHeader) || _recordSize > sizeof(IotaLogRecord)) return CORRUPT;
	if(!_path || strcmp(_path, path)) _openFailures = 0;
	delete[] _path;
	_path = charstar(path);
	_serialBase = _capacity = _firstKey = _lastKey = _firstSerial = _firstGood = 0;
	_lastSerial = -1;

	// SDFS.begin() selects SdFat's current volume. Use one handle, never O_TRUNC.
	bool create = !SD.exists(_path);
	if(create){
		String logPath = _path;
		if(logPath.lastIndexOf('/') > 0){
			String dir = logPath.substring(0, logPath.lastIndexOf('/'));
			if(!SD.exists(dir) && !SD.mkdir(dir)) return IO_ERROR;
		}
	}
	if(!IotaFile.open(_path, create ? O_RDWR | O_CREAT | O_EXCL : O_RDWR)) return IO_ERROR;
	_clusterBytes = SD.clusterSize();
	if(!_clusterBytes){
		IotaFile.close();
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
	_corruptScan = _resync = _partial = _ackRecovered = _firstPending = false;
	_retryFirst = -1;
	int rc = recover();
	// A duplicated prefix is damage, not evidence of a different origin.
	// Let ordinary salvage finish before trying the upstream Current layout.
	if(rc == CORRUPT && _recordSize == sizeof(IotaLogRecord) && _interval == 5 &&
	   _physicalSize / _recordSize > 3600u / _interval) rc = recover(true);
	if(rc){
		_serialBase = 0;
		if(end() != OK) return IO_ERROR;
		// Only count failed scans of an opened integration file. Give a
		// transient fault the full backoff and 30 five-minute waits before
		// preserving the old totals in quarantine and starting fresh.
		if(rc == IO_ERROR && (_recordSize != 32 || ++_openFailures < 40)) return IO_ERROR;
		if(!saveDamaged(_path)){
			_degraded = true;
			bool opened = IotaFile.open(_path, O_RDONLY);
			if(opened) log("IotaLog: damaged %s, quarantine failed (read only)", _path);
			else log("IotaLog: damaged %s, quarantine failed (closed)", _path);
			return CORRUPT;
		}
		// Latch the move even if creating the replacement needs another tick.
		if(quarantined) *quarantined = true;
		if(!IotaFile.open(_path, O_RDWR | O_CREAT | O_EXCL)) return IO_ERROR;
		initCursor();
		_physicalSize = 0;
	}
	_openFailures = 0;
	_lastRetryMs = millis();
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
                        uint32_t minKey, uint32_t maxKey, uint32_t limit, int32_t* firstIO, bool fitMax){
	bool readable = false;
	for(uint32_t s = first; s <= last && s - first <= limit; s++){
		if(s > first && (s - first) % 16 == 0) yield();
		// Don't permanently advance the oldest key past a transient error.
		uint32_t pos = position(s, capacity);
		if(!readAt(pos, &rec, sizeof(rec)) && !readAt(pos, &rec, sizeof(rec))){
			if(firstIO && *firstIO < 0 && !(_partial && pos == position(_firstSerial, _capacity))) *firstIO = s;
			continue;
		}
		readable = true;
		if(rec.valid(_interval) && uint32_t(rec.serial) == s && rec.key >= minKey && rec.key <= maxKey &&
		   (!fitMax || fits(rec.key, maxKey, last - s, _interval))) return OK;
	}
	if(!readable) return IO_ERROR;
	// Continue a long run on the next write. The old key is still a lower bound.
	rec.serial = first + limit + 1;
	rec.key = 0;
	return OK;
}

// Called only by the datalog service. A failed card read can block for
// hundreds of milliseconds; never multiply that cost by query rows.
void IotaLog::maintenance(){
	for(auto p = _logs; p; p = p->_next){
		if(p->_retryFirst < 0 || p->_firstPending || !p->isOpen()) continue;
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
		if(!first.valid(_interval) || first.serial != _retryFirst ||
		   !fits(first.key, _firstKey, _firstGood - _retryFirst, _interval)) continue;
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
int IotaLog::recover(bool legacy){
	invalidate();
	_physicalSize = IotaFile.fileSize();
	if(!_physicalSize) return OK;
	const uint32_t slots = _physicalSize / _recordSize;
	const uint32_t sector = 512u / _recordSize;
	const uint32_t tail = slots > 64 ? slots - 64 : 0;
	const uint32_t hour = 3600u / _interval;
	const uint32_t minimum = max(hour, tail + 1);
	LogHeader rec, newest{}, first;
	// An unreadable sector is a hole only when other headers are readable.
	// Report a failed scan, not proven damage, when every read failed.
	bool readable = false;
	// A short integration record carries cumulative totals. An I/O error
	// beyond the newest confirmed header could hide a *later* total. Don't
	// turn it into free space. Let begin() enforce the retry budget.
	const bool integration = _recordSize == 32;
	bool tailIO = false, prefixIO = false, eofIO = false;
	// readAt deliberately rejects a known short overwrite of the oldest
	// slot. That hole must not prevent the pending writer from reconciling.
	const uint32_t partialSlot = _partial ? position(_firstSerial, _capacity) / _recordSize : slots;

	uint32_t nonzero = 0;
	// In physical order, serial - slot is constant or drops by exactly one
	// lap. Sample both ends, including a sector past a possibly torn slot 0.
	uint32_t high = 0, low = 0, split = 0, seen = 0, end = 0;
	uint32_t head = sector + 1, window = 64, stop = slots;
	for(uint32_t i = 0; ; i++){
		if(i == stop){
			if(!seen || !high) break;
			// Empty EOF window: look for the older lap in preceding blocks.
			if(end > slots - min(slots, window) || window >= min(slots, probeLimit)) break;
			stop = slots - window;
			window = min(slots, window * 2);
			i = max(end, slots - window);
			if(i >= stop) break;
		}
		if(i == head && i < tail && stop == slots){
			if(seen) i = tail;
			else if(!readable) return IO_ERROR;
			else if(head >= probeLimit) return CORRUPT;
			else head = min(probeLimit, head * 2);
		}
		if(i % 16 == 0) yield();
		if(!readAt(i * _recordSize, &rec, sizeof(rec))){
			if(i == partialSlot) continue;
			if(!seen) prefixIO = true;
			if(i >= tail) eofIO = true;
			if(high == low) tailIO = true;
			continue;
		}
		readable = true;
		if(rec.key || rec.serial || rec.hours != 0) nonzero = max(nonzero, i + 1);
		if(!rec.valid(_interval) || uint32_t(rec.serial) < _serialBase + i) continue;
		uint32_t lap = rec.serial - i;
		// A serial that cannot address this slot under any possible capacity
		// is a hole, not evidence for a different lap.
		if(!legacy && lap != _serialBase && lap != low){
			uint32_t r = max(minimum, i + 1);
			while(r <= slots && (lap - _serialBase) % r) r++;
			if(r > slots) continue;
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
	const bool couldWrap = high || _capacity || slots + _preformat >= _maxFileSize / _recordSize;
	if(integration && high == low && (tailIO || (prefixIO && couldWrap && end >= minimum))) return IO_ERROR;
	// An earlier probe can find a high-lap header and clear tailIO, but
	// it cannot prove the unreadable EOF window was empty.
	if(!seen || (end <= tail && high == low)) return integration && eofIO ? IO_ERROR : CORRUPT;

	// A displacement can span multiple laps. Require a unique capacity
	// consistent with both runs and physical EOF, including any torn slots.
	uint32_t capacity = 0, base = _serialBase;
	if(legacy){
		// Only Current could grow after a wrap. Require both sample windows
		// complete, with at most upstream's 32 preformatted slots beyond them.
		if(prefixIO || eofIO || low < hour || end <= hour || nonzero != end ||
		   slots - end > 32 || seen != sector + 1 + end - tail || _physicalSize % _recordSize) return CORRUPT;
		capacity = high - low;
		base = low;
		if(!capacity && low >= end){
			// Not a linear extension: it could be a truncated ring with
			// stale totals. At an exact re-wrap the split disappears too.
			// Recognize only a full configured ring with a sub-day offset
			// from upstream's one-hour minimum. A whole-day offset could
			// equally be the start of a longer log cut to today's logdays.
			if(end != slots || _physicalSize != _maxFileSize || end % (24 * hour)) return CORRUPT;
			base = low % end;
			if(!base || base >= 24 * hour || base % hour) return CORRUPT;
			capacity = end;
		}
		if(capacity && (capacity < end || capacity > slots)) return CORRUPT;
	}
	else if(high != base){
		// Two laps fix R by subtraction even when a whole cluster at EOF is gone.
		uint32_t limit = high == low ? min(slots, end + sector) : slots;
		for(uint32_t r = max(minimum, end); r <= limit; r++){
			if((high - base) % r || (high != low && high - low != r)) continue;
			if(capacity) return CORRUPT;
			capacity = r;
		}
		if(!capacity || seen < 2) return CORRUPT;
		// A single displacement can also be a multiple of an older ring.
		// Padding beyond a torn sector is ambiguous only below retention:
		// lowering logdays wraps at the existing length without trimming it.
		if(!_resync && _recordSize == sizeof(IotaLogRecord) && _interval == 5 &&
		   high == low && high >= 2 * hour && end > hour && nonzero == end &&
		   slots - end > sector && slots - end <= 32 && capacity < _maxFileSize / _recordSize) return CORRUPT;
	}

	if(split){
		// Bound total lap probes, not each run: a long hole at the oldest
		// end must not make an otherwise unambiguous ring unrecoverable.
		uint32_t budget = probeLimit + 32; // holes plus one bisection per serial bit
		uint32_t lo = newest.serial - high + 1;
		while(lo < split){
			uint32_t mid = lo + (split - lo) / 2, i = mid;
			bool missed = false;
			for(; i < split; i++){
				if(!budget) return integration && (missed || tailIO) ? IO_ERROR : CORRUPT;
				budget--;
				if(i % 16 == 0) yield();
				if(!readAt(i * _recordSize, &rec, sizeof(rec))){
					if(i != partialSlot) missed = true;
					continue;
				}
				if(rec.valid(_interval) && (uint32_t(rec.serial) == high + i || uint32_t(rec.serial) == low + i)) break;
			}
			if(i == split || uint32_t(rec.serial) == low + i){
				// A proven older header rules out any failures to its right.
				tailIO = missed || (i == split && tailIO);
				split = mid;
			}
			else { newest = rec; lo = i + 1; }
			yield();
		}
	}

	if(integration && tailIO) return IO_ERROR;
	if(_capacity && _capacity != capacity) return CORRUPT; // resync cannot change the ring
	_serialBase = base;
	uint32_t last = newest.serial;
	uint32_t oldest = capacity ? last + 1 - capacity : base;
	int32_t firstIO = -1;
	if(int rc = firstValid(oldest, last, capacity, first, 1, newest.key - (oldest < last), probeLimit, &firstIO)) return rc;
	if(!first.key){
		if(uint32_t(first.serial) <= last) return CORRUPT;
		first = newest; // only survivor
	}
	if(uint32_t(first.serial) < last){
		if(int rc = firstValid(first.serial + 1, last, capacity, rec, 1, newest.key, holeLimit)) return rc;
		if(rec.key && (first.hours > rec.hours ||
		   !fits(first.key, rec.key, rec.serial - first.serial, _interval))) return CORRUPT;
	}
	uint32_t holes = 0, unreadable = 0, prev = first.key, prevSerial = first.serial;
	double prevHours = first.hours;
	for(uint32_t s = max(oldest, last > 63 ? last - 63 : 0u); s <= last; s++){
		if(s % 16 == 0) yield();
		bool ok = readAt(position(s, capacity), &rec, sizeof(rec));
		if(!ok && integration){
			if(s == last) return IO_ERROR;
			unreadable++;
			continue;
		}
		if(!ok || !rec.valid(_interval) || uint32_t(rec.serial) != s){ holes++; continue; }
		if(s < uint32_t(first.serial)){
			// A transient prefix failure may already have cleared.
			if(integration && firstIO >= 0 && rec.serial >= firstIO && rec.key < first.key) unreadable++;
			else holes++;
			continue;
		}
		if(!fits(prev, rec.key, s - prevSerial, _interval) || (s == last && rec.hours < prevHours)) return CORRUPT;
		prev = rec.key;
		prevSerial = s;
		prevHours = rec.hours;
	}
	if(holes > sector || prev != newest.key) return CORRUPT;
	// Only integration logs discount unreadable slots from the damage budget.
	if(holes + unreadable > sector) return IO_ERROR;
	_capacity = capacity;
	_retryFirst = firstIO;
	_firstSerial = oldest;
	_firstPending = false;
	_firstGood = first.serial;
	_firstKey = first.key;
	_lastSerial = last;
	_lastKey = newest.key;
	// Count only sampled slots inside the log, never preformat beyond it.
	uint32_t sampled = min(tail, sector + 1) + (capacity ? capacity : last + 1 - base) - tail;
	if(holes || unreadable || seen < sampled || slots - end > _preformat || _firstGood != _firstSerial || _physicalSize % _recordSize)
		log("IotaLog: salvaged %s through serial %d", _path, _lastSerial);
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
		if(!first.key) return CORRUPT;
		_firstPending = false;
		_firstGood = lowSerial = first.serial;
		_firstKey = lowKey = first.key;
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
	publish(callerRecord, rec);
	callerRecord->UNIXtime = key;
	return key > _lastKey || key < _firstKey ? OUT_OF_RANGE : OK;
}

int IotaLog::readNext(IotaLogRecord* callerRecord){
	if(int rc = reconcile()) return rc;
	if(callerRecord->serial >= _lastSerial) return OUT_OF_RANGE;
	IotaLogRecord rec;
	if(int rc = readThrough(&rec, callerRecord->serial + 1, 1)) return rc;
	publish(callerRecord, rec);
	return OK;
}

int IotaLog::end(){
	invalidate();
	if(_index) _index->claimed = false;
	_index = nullptr;
	_degraded = false;
	return IotaFile.close() ? OK : IO_ERROR;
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
	if(rec->serial != serial || rec->UNIXtime % _interval ||
	   (serial == _firstGood && !_firstPending && rec->UNIXtime != _firstKey) ||
	   (serial == _lastSerial && rec->UNIXtime != _lastKey) ||
	   !fits(_firstKey, rec->UNIXtime, serial - _firstGood, _interval) ||
	   !fits(rec->UNIXtime, _lastKey, _lastSerial - serial, _interval) ||
	   !isfinite(rec->logHours) || rec->logHours < 0) return CORRUPT;
	return OK;
}

void IotaLog::publish(IotaLogRecord* callerRecord, const IotaLogRecord& rec){
	memcpy(callerRecord, &rec, _recordSize);
	_cacheKey[_cacheWrap] = rec.UNIXtime;
	_cacheSerial[_cacheWrap] = rec.serial;
	_cacheWrap = (_cacheWrap + 1) % _cacheSize;
}

int IotaLog::readSerial(IotaLogRecord* callerRecord, int32_t serial){
	IotaLogRecord rec;
	if(int rc = readRecord(&rec, serial)) return rc;
	publish(callerRecord, rec);
	return OK;
}

// History may need a baseline read before retrying a failed write.
int IotaLog::reconcile(){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(IotaFile.fileSize() < _physicalSize) return ioError();
	if(!_resync) return OK;
	// A datalog scan can classify unreadable sectors as damage. Suppress
	// repeated scans per query row, but let a recovered card rejoin. The
	// oldest-slot retry clock is idle while the handle is out of sync.
	if(_corruptScan && uint32_t(millis() - _lastRetryMs) < 60000) return CORRUPT;
	_corruptScan = false;
	invalidate();
	uint32_t previous = _lastKey;
	if(!IotaFile.sync()) return IO_ERROR;
	if(int rc = recover()){
		invalidate();
		if(rc == CORRUPT){ _corruptScan = true; _lastRetryMs = millis(); }
		return rc;
	}
	for(uint32_t i=0; i<_cacheSize; i++) _cacheKey[i] = 0;
	_ackRecovered = _lastKey > previous;
	_syncedKey = _lastKey;
	_resync = _partial = false;
	return OK;
}

int IotaLog::write(IotaLogRecord* callerRecord){
	if(int rc = reconcile()){
		_ackRecovered = false;
		return rc;
	}
	bool recovered = _ackRecovered;
	_ackRecovered = false;
	if(recovered && callerRecord->UNIXtime == _lastKey){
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
	if(!seekTo(pos)) return ioError();
	_resync = _partial = capacity != 0;
	if(IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return ioError();
	remember();
	_partial = false;
	if(!capacity && pos == _physicalSize && _preformat){
		rec = IotaLogRecord();
		for(uint32_t i=0; i<_preformat && IotaFile.fileSize() < _maxFileSize; i++){
			if(IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return ioError();
			remember();
		}
	}

	// File growth must publish the new extent. Overwrites need a directory
	// update only once per minute of data (12 Current records, one History).
	bool syncDue = IotaFile.fileSize() > _physicalSize || callerRecord->UNIXtime - _syncedKey >= 60;
	if(_lastKey != _syncedKey) _resync = true;
	if(syncDue && !IotaFile.sync()) return ioError();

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
	_resync = false;
	return OK;
}
