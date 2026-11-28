# The PR comment's metrics of a vfs_speedtest CSV, under -v prefix=: per
# operation the peak and the average of the mean column ($3), and the average
# of the max column ($6), as the chart's reference lines.
/# File Size Performance Summary for/ { op=$NF; sub(/.* for[[:space:]]*/, "", op); next }
/^file_size_bytes,/ { next }
op != "" && NF >= 6 && $3+0 == $3 {
  if ($3+0 > peak[op]) peak[op]=$3+0
  sum_mean[op] += $3+0
  sum_max[op] += $6+0
  n[op]++
  next
}
{ op="" }
END {
  split("Read Write Copy ServerCopy", order, " ")
  for (i=1; i<=4; i++) {
    o=order[i]
    if (!(o in peak)) continue
    slug=tolower(o)
    # The Read and Write peaks are also the comment's headline figures; the
    # history keeps one entry per key.
    if (o == "Read" || o == "Write")
      printf "inline|%s.%s.peak_mean_mbs|Peak %s|MB/s|%.0f\n",
        prefix, slug, o, peak[o]
    printf "table|%s.%s.peak_mean_mbs|%s peak mean|MB/s|%.0f\n",
      prefix, slug, o, peak[o]
    printf "table|%s.%s.avg_mean_mbs|%s avg mean|MB/s|%.0f\n",
      prefix, slug, o, sum_mean[o]/n[o]
    printf "table|%s.%s.avg_max_mbs|%s avg max|MB/s|%.0f\n",
      prefix, slug, o, sum_max[o]/n[o]
  }
}
