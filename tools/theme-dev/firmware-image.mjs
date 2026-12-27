// A made-up firmware image, built like test_otaweb.cpp does, for the tests here.
// signer is R for this project's signature, O for the owner's, in firmware_mock.py.
export function make({build = 'abc123de', epoch = 1700000001, signer, size = 8192, stamp = true, cut} = {}) {
  const raw = Buffer.alloc(size);
  raw[0] = raw[4096] = 0xe9;
  raw[2] = 2;
  if (stamp) { raw.write('IWT1BID!', 4216, 'latin1'); raw.writeUInt32LE(epoch, 4224); raw.write(build, 4228, 'latin1'); }
  if (cut) raw.fill(0, 4216, 4240).write('IWT1BID!', size - 8, 'latin1'); // the stamp starts, and the file ends
  let crc = 0xffffffff;
  for (const byte of raw) for (let bit = 128; bit; bit >>= 1) { const high = crc >>> 31; crc = crc << 1 >>> 0; if (Boolean(high) !== Boolean(byte & bit)) crc = (crc ^ 0x04c11db7) >>> 0; }
  raw.writeUInt32LE(size, 0x1010);
  raw.writeUInt32LE(crc, 0x1014);
  if (!signer) return raw;
  const end = Buffer.alloc(4);
  end.writeUInt32LE(256);
  return Buffer.concat([raw, Buffer.alloc(256, signer), end]);
}
