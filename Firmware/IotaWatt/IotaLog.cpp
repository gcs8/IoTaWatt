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

	bool valid() const {
		return key && serial >= 0 && isfinite(hours) && hours >= 0;
	}
};

bool IotaLog::readAt(uint32_t pos, void* data, uint16_t size){
	return IotaFile.seekSet(pos) && IotaFile.read((uint8_t*)data, size) == size;
}

int IotaLog::begin(const char* path){
	if(_degraded) return CORRUPT;
	if(IotaFile) return _resync ? IO_ERROR : OK;
	if(_recordSize < sizeof(LogHeader) || _recordSize > sizeof(IotaLogRecord)) return CORRUPT;
	delete[] _path;
	_path = charstar(path);
	_capacity = _firstKey = _lastKey = _firstSerial = _firstGood = 0;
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
	_resync = false;
	int rc = recover();
	if(rc){
		// An I/O error says nothing about the contents. Retry without moving the file.
		if(!IotaFile.close() || rc == IO_ERROR) return IO_ERROR;
		String damaged = String(_path) + ".damaged-" + String(localTime());
		if(SD.exists(damaged) || !SDFS.rename(_path, damaged.c_str())){
			_degraded = true;
			bool opened = IotaFile.open(_path, O_RDONLY);
			log("IotaLog: damaged %s, quarantine failed (%s)", _path, opened ? "read only" : "closed");
			return CORRUPT;
		}
		log("IotaLog: damaged log saved as %s", damaged.c_str());
		if(!IotaFile.open(_path, O_RDWR | O_CREAT | O_EXCL)) return IO_ERROR;
		_physicalSize = 0;
	}
	_syncedKey = _lastKey;
	for(uint32_t i=0; i<_cacheSize; i++){
		_cacheKey[i] = _firstKey;
		_cacheSerial[i] = _firstGood;
	}
	return OK;
}

static constexpr uint32_t holeLimit = 64;

// Holes keep their serials. Only the key bound moves to the first readable slot.
int IotaLog::firstValid(uint32_t first, uint32_t last, uint32_t capacity, LogHeader& rec,
                        uint32_t minKey, uint32_t maxKey){
	for(uint32_t s = first; s <= last && s - first <= holeLimit; s++){
		if(s > first && (s - first) % 16 == 0) yield();
		if(!readAt(position(s, capacity), &rec, sizeof(rec))) return IO_ERROR;
		if(rec.valid() && uint32_t(rec.serial) == s && rec.key >= minKey && rec.key <= maxKey) return OK;
	}
	// Continue a long run on the next write. The old key is still a lower bound.
	rec.serial = first + holeLimit + 1;
	rec.key = 0;
	return OK;
}

int IotaLog::recover(){
	_physicalSize = IotaFile.fileSize();
	if(!_physicalSize) return OK;
	const uint32_t slots = _physicalSize / _recordSize;
	const uint32_t sector = 512u / _recordSize;
	const uint32_t tail = slots > 64 ? slots - 64 : 0;
	const uint32_t minimum = max(3600u / _interval, tail + 1);
	LogHeader rec, newest{}, first;

	// In physical order, serial - slot is constant or drops by exactly one
	// lap. Sample both ends, including a sector past a possibly torn slot 0.
	uint32_t high = 0, low = 0, split = 0, seen = 0, end = 0;
	for(uint32_t i = 0; i < slots; i++){
		if(i > sector && i < tail && (seen || i > holeLimit)) i = tail;
		if(!readAt(position(i, 0), &rec, sizeof(rec))) return IO_ERROR;
		if(i % 16 == 0) yield();
		if(!rec.valid() || uint32_t(rec.serial) < i) continue;
		uint32_t lap = rec.serial - i;
		// A serial that cannot address this slot under any possible capacity
		// is a hole, not evidence for a different lap.
		if(lap && lap != low){
			uint32_t r = max(minimum, i + 1);
			while(r <= slots && lap % r) r++;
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
		if(lap == high) newest = rec;
	}
	if(!seen || end <= tail) return CORRUPT;

	// A displacement can span multiple laps. Require a unique capacity
	// consistent with both runs and physical EOF, including any torn slots.
	uint32_t capacity = 0;
	if(high){
		for(uint32_t r = max(minimum, end); r <= min(slots, end + sector); r++){
			if(high % r || (high != low && high - low != r)) continue;
			if(capacity) return CORRUPT;
			capacity = r;
		}
		if(!capacity || seen < 2) return CORRUPT;

		// Bound total lap probes, not each run: a long hole at the oldest
		// end must not make an otherwise unambiguous ring unrecoverable.
		uint32_t budget = 512;
		uint32_t lo = newest.serial - high + 1;
		while(lo < split){
			uint32_t mid = lo + (split - lo) / 2, i = mid;
			for(; i < split; i++){
				if(!budget) return CORRUPT;
				budget--;
				if(i % 16 == 0) yield();
				if(!readAt(position(i, 0), &rec, sizeof(rec))) return IO_ERROR;
				if(rec.valid() && (uint32_t(rec.serial) == high + i || uint32_t(rec.serial) == low + i)) break;
			}
			if(i == split || uint32_t(rec.serial) == low + i) split = mid;
			else { newest = rec; lo = i + 1; }
			yield();
		}
	}

	if(_capacity && _capacity != capacity) return CORRUPT; // resync cannot change the ring
	uint32_t last = newest.serial;
	uint32_t oldest = capacity ? last + 1 - capacity : 0;
	if(int rc = firstValid(oldest, last, capacity, first, 1, newest.key - (oldest < last))) return rc;
	if(!first.key && uint32_t(first.serial) > last) first = newest; // only survivor
	uint32_t holes = 0;
	uint32_t prev = 0;
	for(uint32_t s = max(oldest, last > 63 ? last - 63 : 0u); s <= last; s++){
		if(s % 16 == 0) yield();
		if(!readAt(position(s, capacity), &rec, sizeof(rec))) return IO_ERROR;
		if(!rec.valid() || uint32_t(rec.serial) != s || s < uint32_t(first.serial)){ holes++; continue; }
		if(rec.key <= prev || rec.key < first.key) return CORRUPT;
		prev = rec.key;
	}
	if(holes > sector || prev != newest.key) return CORRUPT;
	_capacity = capacity;
	_firstSerial = oldest;
	_firstGood = first.serial;
	_firstKey = first.key;
	_lastSerial = last;
	_lastKey = newest.key;
	// Count only sampled slots inside the log, never preformat beyond it.
	uint32_t sampled = min(tail, sector + 1) + (capacity ? capacity : last + 1) - tail;
	if(holes || seen < sampled || slots - end > _preformat || _firstGood != _firstSerial || _physicalSize % _recordSize)
		log("IotaLog: salvaged %s through serial %d", _path, _lastSerial);
	return OK;
}

// Only damaged slots are skippable. Never turn a short read into a gap.
int IotaLog::readThrough(IotaLogRecord* rec, int32_t serial, int step){
	for(uint32_t i = 0; i <= holeLimit; i++){
		int rc = readRecord(rec, serial);
		if(rc != CORRUPT) return rc;
		if(i % 16 == 15) yield();
		if(serial == (step > 0 ? _lastSerial : _firstSerial)) break;
		serial += step;
	}
	return CORRUPT;
}

int IotaLog::readKey(IotaLogRecord* callerRecord){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(_lastSerial < 0) return OUT_OF_RANGE;
	uint32_t key = callerRecord->UNIXtime - callerRecord->UNIXtime % _interval;
	uint32_t lowKey = _firstKey, highKey = _lastKey;
	int32_t lowSerial = _firstGood, highSerial = _lastSerial;
	for(uint32_t i=0; i<_cacheSize; i++){
		if(_cacheSerial[i] < _firstGood) continue;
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
	while(key > lowKey && key < highKey && highSerial - lowSerial > 1){
		int32_t span = highSerial - lowSerial;
		uint32_t left = (key - lowKey) / _interval;
		uint32_t right = (highKey - key) / _interval;
		int32_t probe = lowSerial + span / 2;
		if(interpolate && left && left < uint32_t(span)) probe = lowSerial + left;
		else if(interpolate && right && right < uint32_t(span)) probe = highSerial - right;
		interpolate = false;  // after a miss, halve the remaining range on every probe
		// Probe forward first. Exclude the entire gap on the side we discard,
		// so that even a probe landing next to the upper bound makes progress.
		int rc = readThrough(&rec, probe, 1);
		if(rc == CORRUPT) rc = readThrough(&rec, probe, -1);
		if(rc) return rc;
		if(rec.UNIXtime <= key){
			lowKey = rec.UNIXtime;
			lowSerial = max(probe, rec.serial);
			// A backward hit means the next holeLimit slots were unreadable.
			if(rec.serial < probe && key - lowKey <= holeLimit * _interval) break;
		}
		else {
			highKey = rec.UNIXtime;
			highSerial = min(probe, rec.serial);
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
	// At a leading hole there is no predecessor. Publish the first readable
	// neighbour, but retain OUT_OF_RANGE before the missing intervals.
	uint32_t leading = min(holeLimit, uint32_t(_firstGood - _firstSerial)) * _interval;
	return key > _lastKey || (key < _firstKey && _firstKey - key > leading) ? OUT_OF_RANGE : OK;
}

int IotaLog::readNext(IotaLogRecord* callerRecord){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(callerRecord->serial >= _lastSerial) return OUT_OF_RANGE;
	IotaLogRecord rec;
	if(int rc = readThrough(&rec, callerRecord->serial + 1, 1)) return rc;
	publish(callerRecord, rec);
	return OK;
}

int IotaLog::end(){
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
uint32_t IotaLog::fileSize(){return position(_capacity ? _capacity : uint32_t(_lastSerial) + 1, 0);}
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
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(serial < _firstSerial || serial > _lastSerial) return OUT_OF_RANGE;
	if(!readAt(position(serial, _capacity), rec, _recordSize)) return IO_ERROR;
	if(rec->serial != serial || !rec->UNIXtime || rec->UNIXtime < _firstKey || rec->UNIXtime > _lastKey ||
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

int IotaLog::write(IotaLogRecord* callerRecord){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	// A failed batch sync invalidates the provisional tail. Flush SdFat's
	// dirty cache before trusting the file again. The retry may already be there.
	if(_resync){
		if(!IotaFile.sync()) return IO_ERROR;
		if(int rc = recover()) return rc;
		for(uint32_t i=0; i<_cacheSize; i++) _cacheKey[i] = 0;
		_resync = false;
		_syncedKey = _lastKey;
		if(callerRecord->UNIXtime == _lastKey){
			callerRecord->serial = _lastSerial;
			return OK;
		}
	}
	if(callerRecord->UNIXtime <= _lastKey) return OUT_OF_RANGE;
	if(_lastSerial == INT32_MAX) return CORRUPT;

	uint32_t serial = _lastSerial + 1;
	uint32_t capacity = _capacity;
	if(!capacity && fileSize() >= _maxFileSize) capacity = serial;
	uint32_t pos = position(serial, capacity);

	IotaLogRecord rec;
	memcpy(&rec, callerRecord, _recordSize);
	rec.serial = serial;
	if(!IotaFile.seekSet(pos) || IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return IO_ERROR;
	if(!capacity && pos == _physicalSize && _preformat){
		rec = IotaLogRecord();
		for(uint32_t i=0; i<_preformat && IotaFile.fileSize() < _maxFileSize; i++){
			if(IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return IO_ERROR;
		}
	}

	// File growth must publish the new extent. Overwrites need a directory
	// update only once per minute of data (12 Current records, one History).
	bool syncDue = IotaFile.fileSize() > _physicalSize || callerRecord->UNIXtime - _syncedKey >= 60;
	// An overwrite may already be visible. Block reads on any subsequent
	// failure until the retry has recovered the actual on-card bounds.
	_resync = capacity || _lastKey != _syncedKey;
	if(syncDue && !IotaFile.sync()) return IO_ERROR;

	if(capacity || (serial && !_firstKey)){
		// Resume a long leading gap even before wrap. Restore the next
		// writer position without walking the FAT back after the probe.
		uint32_t first = capacity ? serial + 1 - capacity : 0;
		fspos_t writer;
		IotaFile.fgetpos(&writer);
		LogHeader oldest;
		uint32_t start = max(first, uint32_t(_firstGood));
		uint32_t minKey = _firstKey + (first > uint32_t(_firstGood));
		int rc = firstValid(start, serial, capacity, oldest, minKey, callerRecord->UNIXtime);
		IotaFile.fsetpos(&writer);
		if(rc){ _resync = true; return rc; }
		_capacity = capacity;
		_firstSerial = first;
		_firstGood = oldest.serial;
		if(oldest.key) _firstKey = oldest.key;
	}
	else if(!serial) _firstKey = callerRecord->UNIXtime;
	_resync = false;
	_physicalSize = IotaFile.fileSize();
	_lastKey = callerRecord->UNIXtime;
	callerRecord->serial = ++_lastSerial;
	if(syncDue) _syncedKey = _lastKey;
	return OK;
}
