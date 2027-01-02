#!/bin/bash
# Merge this run's metrics into the history on gh-pages and publish it. Runs of
# other pull requests push there at the same time. A run that loses such a race
# starts over on the fresh history, so that it drops none of their values: a merge
# replaces the values of its own pull request and sections alone.
#
# usage: publish_history.sh ARGUMENT...
# The arguments are the sections, adjustments and ratios of perf_history.pl. Its
# fragments go to GITHUB_OUTPUT, and the merged history to ./history.yml. The
# workflow gives GH_TOKEN, GH_REPO, PR_NUMBER and PUSHED_AT, the time of the
# values: the commit's push, so that a repeated merge writes the same.
# Exit status: 1 where no push succeeded. Both are written all the same, unless
# the history could not even be fetched.
set -eu

here=$(dirname "$0")
pages=$(mktemp -d)
fragments=$(mktemp)
history=perf-history/history.yml
remote=${PAGES_REMOTE:-https://x-access-token:$GH_TOKEN@github.com/$GH_REPO.git}
published=1
trap 'rm -rf "$pages" "$fragments"' EXIT

git init --quiet "$pages"
git -C "$pages" config user.name "github-actions[bot]"
git -C "$pages" config user.email "github-actions[bot]@users.noreply.github.com"

for attempt in $(seq 10); do
    [[ "$attempt" -eq 1 ]] || sleep $((RANDOM % 10 + 1))
    git -C "$pages" fetch --quiet --depth 1 "$remote" gh-pages || continue
    git -C "$pages" reset --quiet --hard FETCH_HEAD
    : > "$fragments"
    perl "$here/perf_history.pl" --history "$pages/$history" --pr "$PR_NUMBER" \
        --timestamp "$PUSHED_AT" --github-output "$fragments" "$@"
    cp "$pages/$history" history.yml
    git -C "$pages" add "$history"
    git -C "$pages" diff --cached --quiet \
        || git -C "$pages" commit --quiet -m "perf-history: metrics for PR $PR_NUMBER"

    if git -C "$pages" push --quiet "$remote" HEAD:gh-pages; then
        published=0
        break
    fi

    echo "Another run has pushed first (attempt $attempt): merging again"
done

cat "$fragments" >> "$GITHUB_OUTPUT"
exit "$published"
