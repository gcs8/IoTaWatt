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
	_fileSize = _entries = _wrap = _ringSize = _firstKey = _lastKey = _firstSerial = 0;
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
		_cacheSerial[i] = _firstSerial;
	}
	return OK;
}

int IotaLog::recover(){
	_physicalSize = IotaFile.fileSize();
	if(!_physicalSize) return OK;
	uint32_t slots = _physicalSize / _recordSize;
	if(!slots) return CORRUPT;
	LogHeader first, last, rec;
	uint32_t start = 0;
	if(!readAt(0, &first, sizeof(first))) return IO_ERROR;
	if(!readAt((slots - 1) * _recordSize, &last, sizeof(last))) return IO_ERROR;

	// Find the last valid header even if slot zero is torn. Read the final
	// 64 slots forward so crossing a cluster does not restart the FAT walk.
	uint32_t end = slots;
	if(!last.valid()){
		LogHeader eof = last;
		end = 0;
		for(uint32_t i = slots > 64 ? slots - 64 : 0; i < slots - 1; i++){
			if(!readAt(i * _recordSize, &rec, sizeof(rec))) return IO_ERROR;
			if(rec.valid()){
				last = rec;
				end = i + 1;
			}
		}
		if(!end) return CORRUPT;
		// If both sides of EOF tore, a consecutive serial still identifies
		// the damaged final slot as part of the ring, not as padding.
		if(!first.valid() && end + 1 == slots && eof.key > last.key &&
		   eof.serial > 0 && eof.serial - 1 == last.serial) end = slots;
	}

	// A wrapped file has consecutive serials across EOF. Locate the older run
	// by its serial offset: torn records just before it belong to the tail.
	if(first.valid() && first.key > last.key && first.serial - 1 == last.serial){
		uint32_t lo = 0, hi = end - 1;
		while(hi - lo > 1){
			uint32_t mid = lo + (hi - lo) / 2;
			if(!readAt(mid * _recordSize, &rec, sizeof(rec))) return IO_ERROR;
			if(rec.valid() && rec.key < first.key && rec.serial == first.serial - int32_t(end - mid)) hi = mid;
			else lo = mid;
			yield();
		}
		start = hi;
		if(!readAt(start * _recordSize, &first, sizeof(first))) return IO_ERROR;
	}
	// A torn sector can straddle the ring boundary at byte zero.
	else if(end > 2 && (!first.valid() || first.key > last.key || first.serial > last.serial)){
		while(start < 2){
			if(!readAt((start + 1) * _recordSize, &rec, sizeof(rec))) return IO_ERROR;
			if(first.valid() && rec.valid() && first.key < rec.key && first.serial == rec.serial - 1) break;
			first = rec;
			start++;
		}
	}
	if(!first.valid()) return CORRUPT;
	// A nonzero first serial also identifies a ring between laps (start == 0).
	bool wrapped = start || first.serial;
	if(wrapped) slots = end;

	// One forward pass over the tail, including up to 48 preformatted records.
	// Check a predecessor as well as the endpoint. Never skip an interior hole
	// and join two runs. The wrap search above takes at most 28 probes.
	uint32_t from = slots > 64 ? slots - 64 : 0;
	uint32_t entries = from;
	bool damaged = _physicalSize % _recordSize != 0;
	last = first;
	for(uint32_t i = from; i < slots; i++){
		uint32_t pos = ((start + i) % slots) * _recordSize;
		if(!readAt(pos, &rec, sizeof(rec))) return IO_ERROR;
		if(i == entries && rec.valid() && int64_t(rec.serial) == int64_t(first.serial) + i &&
		   (!i || rec.key > last.key)){
			last = rec;
			entries++;
		}
		else if(start || rec.key || rec.serial || rec.hours != 0){
			if(i - entries >= 2) return CORRUPT;
			damaged = true;
		}
		if(i % 16 == 15) yield();
	}
	if(entries <= from || (from && entries - from < 2)) return CORRUPT;
	if(slots - entries > _preformat) damaged = true;
	_firstKey = first.key;
	_firstSerial = first.serial;
	_lastKey = last.key;
	_lastSerial = last.serial;
	_wrap = start * _recordSize;
	_ringSize = wrapped ? slots * _recordSize : 0;
	_entries = entries;
	_fileSize = entries * _recordSize;
	_maxFileSize = max(_fileSize, _maxFileSize);
	if(damaged) log("IotaLog: salvaged %s through serial %d", _path, _lastSerial);
	return OK;
}

int IotaLog::readKey(IotaLogRecord* callerRecord){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(!_entries) return OUT_OF_RANGE;
	uint32_t key = callerRecord->UNIXtime - callerRecord->UNIXtime % _interval;
	uint32_t lowKey = _firstKey, highKey = _lastKey;
	int32_t lowSerial = _firstSerial, highSerial = _lastSerial;
	for(uint32_t i=0; i<_cacheSize; i++){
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
		if(int rc = readRecord(&rec, probe)) return rc;
		if(rec.UNIXtime <= lowKey || rec.UNIXtime >= highKey) return CORRUPT;
		if(rec.UNIXtime <= key){
			lowKey = rec.UNIXtime;
			lowSerial = probe;
		}
		else {
			highKey = rec.UNIXtime;
			highSerial = probe;
		}
	}
	bool upper = key >= highKey;
	uint32_t physicalKey = upper ? highKey : lowKey;
	if(rec.UNIXtime != physicalKey){
		if(int rc = readRecord(&rec, upper ? highSerial : lowSerial)) return rc;
		if(rec.UNIXtime != physicalKey) return CORRUPT;
	}
	publish(callerRecord, rec);
	callerRecord->UNIXtime = key;
	return key < _firstKey || key > _lastKey ? OUT_OF_RANGE : OK;
}

int IotaLog::readNext(IotaLogRecord* callerRecord){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(callerRecord->serial >= _lastSerial) return OUT_OF_RANGE;
	return readSerial(callerRecord, callerRecord->serial + 1);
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
uint32_t IotaLog::fileSize(){return _fileSize;}
uint32_t IotaLog::interval(){return _interval;}

uint32_t IotaLog::setDays(uint32_t days){
		// 64-bit: days * 256 * 17280 overflows uint32 above ~970 days. Clamp to the largest
		// whole number of records a 32-bit file size/position can hold.
	uint64_t wanted = (uint64_t)days * _recordSize * (86400UL / _interval);
	uint64_t limit = (0xFFFFFFFFULL / _recordSize) * _recordSize;
	_maxFileSize = max(_fileSize, (uint32_t)min(wanted, limit));
	_maxFileSize = max(_maxFileSize, (uint32_t)(_recordSize * (3600UL / _interval)));
	return _maxFileSize / (_recordSize * (86400 / _interval));
}

int IotaLog::readRecord(IotaLogRecord* rec, int32_t serial){
	if(_degraded) return CORRUPT;
	if(!IotaFile) return CLOSED;
	if(_resync) return IO_ERROR;
	if(serial < _firstSerial || serial > _lastSerial) return OUT_OF_RANGE;
	uint32_t pos = (serial - _firstSerial) * uint32_t(_recordSize);
	if(_ringSize) pos = (uint64_t(pos) + _wrap) % _ringSize;
	if(!readAt(pos, rec, _recordSize)) return IO_ERROR;
	if(rec->serial != serial || rec->UNIXtime < _firstKey || rec->UNIXtime > _lastKey ||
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
		_resync = false;
		_syncedKey = _lastKey;
		if(callerRecord->UNIXtime == _lastKey){
			callerRecord->serial = _lastSerial;
			return OK;
		}
	}
	if(callerRecord->UNIXtime <= _lastKey) return OUT_OF_RANGE;
	if(_lastSerial == INT32_MAX) return CORRUPT;

	// Fill salvaged slots before eviction. The ring stops at the last whole
	// record in use when wrapping starts, not necessarily at physical EOF.
	uint32_t limit = _ringSize ? _ringSize : _maxFileSize;
	bool full = _fileSize >= limit;
	uint32_t pos = (uint64_t(_wrap) + _fileSize) % limit;

	IotaLogRecord rec;
	memcpy(&rec, callerRecord, _recordSize);
	rec.serial = _lastSerial + 1;
	if(!IotaFile.seekSet(pos) || IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return IO_ERROR;
	if(!full && !_ringSize && _fileSize == _physicalSize && _preformat){
		rec = IotaLogRecord();
		for(uint32_t i=0; i<_preformat && IotaFile.fileSize() < _maxFileSize; i++){
			if(IotaFile.write((uint8_t*)&rec, _recordSize) != _recordSize) return IO_ERROR;
		}
	}

	// File growth must publish the new extent. Overwrites need a directory
	// update only once per minute of data (12 Current records, one History).
	bool syncDue = IotaFile.fileSize() > _physicalSize || callerRecord->UNIXtime - _syncedKey >= 60;
	if(syncDue && !IotaFile.sync()){
		if(_lastKey != _syncedKey){
			// Keep the published bounds: catch-up services must not see an empty log.
			_resync = true;
			for(uint32_t i=0; i<_cacheSize; i++) _cacheKey[i] = 0;
		}
		return IO_ERROR;
	}

	if(full){
		// Read forward, then restore the exact write position. Even seeking
		// back one header at a cluster boundary would walk the FAT from zero.
		uint32_t next = (_wrap + _recordSize) % limit;
		if(!IotaFile.seekSet(next)) return IO_ERROR;
		fspos_t writer;
		IotaFile.fgetpos(&writer);
		LogHeader oldest;
		if(IotaFile.read((uint8_t*)&oldest, sizeof(oldest)) != sizeof(oldest)) return IO_ERROR;
		IotaFile.fsetpos(&writer);
		if(!oldest.valid() || oldest.serial != _firstSerial + 1 ||
		   oldest.key <= _firstKey || oldest.key > _lastKey) return CORRUPT;
		_ringSize = limit;
		_wrap = next;
		_firstKey = oldest.key;
		_firstSerial = oldest.serial;
	}
	else {
		if(!_entries) _firstKey = callerRecord->UNIXtime;
		_entries++;
		_fileSize += _recordSize;
	}
	_physicalSize = IotaFile.fileSize();
	_lastKey = callerRecord->UNIXtime;
	callerRecord->serial = ++_lastSerial;
	if(syncDue) _syncedKey = _lastKey;
	return OK;
}
