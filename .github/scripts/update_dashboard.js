// Put macos-part.md between the macOS markers of the pull request's dashboard
// comment. A comment of another commit stays as it is: the run that posted it
// brings its own part.
const fs = require('node:fs');

const START = '<!-- macos -->';
const END = '<!-- /macos -->';

module.exports = async function updateDashboard({ github, context, core }) {
  const where = { owner: context.repo.owner, repo: context.repo.repo };
  const comments = await github.paginate(github.rest.issues.listComments, {
    ...where,
    issue_number: context.issue.number,
    per_page: 100,
  });
  const comment = comments.find(
    (c) =>
      c.user.login === 'github-actions[bot]' &&
      c.body.includes('<!-- perf-dashboard -->') &&
      c.body.includes(`**Commit:** \`${process.env.COMMIT}\``) &&
      c.body.includes(START) &&
      c.body.includes(END),
  );

  if (!comment) {
    core.warning('No dashboard comment of this commit has a place for the macOS part');
    return;
  }

  const before = comment.body.slice(0, comment.body.indexOf(START) + START.length);
  const after = comment.body.slice(comment.body.indexOf(END));
  const part = fs.readFileSync('macos-part.md', 'utf8').trim();
  await github.rest.issues.updateComment({
    ...where,
    comment_id: comment.id,
    body: `${before}\n${part}\n${after}`,
  });
};
