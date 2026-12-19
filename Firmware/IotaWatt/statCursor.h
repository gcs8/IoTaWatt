#pragma once

// The stats interval can straddle any number of Current snapshots. When the
// logger drains a bucket, move the stats origin by exactly the same amount.
// This keeps (bucket - origin) invariant and frees the logger's two arrays
// of doubles for the integration snapshot. Both services run in loop context.
struct StatCursor {
  double first, second;

  static StatCursor& at(int channel){
    static StatCursor cursors[MAXINPUTS];
    return cursors[channel];
  }

  void drain(dataBuckets& bucket){
    first -= bucket.accum1;
    second -= bucket.accum2;
    bucket.accum1 = bucket.accum2 = 0;
  }
};
