import { readdir, readFile, writeFile } from 'node:fs/promises'
import { basename, join, relative, sep } from 'node:path'
import { fileURLToPath } from 'node:url'

const docsDirectory = fileURLToPath(new URL('../../docs/', import.meta.url))
const output = new URL('../src/guides/docs-catalog.md', import.meta.url)
const groupOrder = [
  'architecture', 'protocols', 'operations', 'boards', 'user manual',
  'proposals', 'releases', 'reviews', 'development',
]

async function markdownFiles(directory) {
  const files = []
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const location = join(directory, entry.name)
    if (entry.isDirectory()) files.push(...await markdownFiles(location))
    if (entry.isFile() && /\.md$/i.test(entry.name)) files.push(location)
  }
  return files
}

function firstHeading(markdown, fallback) {
  const body = markdown.replace(/^\uFEFF/, '')
    .replace(/^---[ \t]*\r?\n[\s\S]*?\r?\n(?:---|\.\.\.)[ \t]*(?:\r?\n|$)/, '')
  let fence
  for (const line of body.split(/\r?\n/)) {
    const marker = /^ {0,3}(`{3,}|~{3,})(.*)$/.exec(line)
    if (marker) {
      if (!fence) fence = marker[1]
      else if (marker[1][0] === fence[0] && marker[1].length >= fence.length && !marker[2].trim()) {
        fence = undefined
      }
      continue
    }
    if (fence) continue
    const heading = /^ {0,3}#[ \t]+(.+?)\s*$/.exec(line)?.[1]
    if (heading) return heading.replace(/[ \t]+#+[ \t]*$/, '').trim() || fallback
  }
  return fallback
}

function titleCell(title) {
  // Entities keep the text out of Markdown syntax. v-pre also protects any
  // mustaches that a Markdown renderer decodes before Vue compilation.
  const escaped = title.replace(/[&<>{}|\[\]*_`\\~]/g, character => `&#${character.codePointAt(0)};`)
  return `<span v-pre>${escaped}</span>`
}

function pathCell(path) {
  const separator = '`'.repeat(1 + Math.max(0, ...Array.from(path.matchAll(/`+/g), part => part[0].length)))
  return `<span v-pre>${separator} ${path.replaceAll('|', '\\|')} ${separator}</span>`
}

const groups = new Map(groupOrder.map(name => [name, []]))
const files = (await markdownFiles(docsDirectory)).sort()
for (const file of files) {
  const parts = relative(docsDirectory, file).split(sep)
  const group = parts.length > 1 ? parts[0] : 'Gốc'
  if (!groups.has(group)) groups.set(group, [])
  const title = firstHeading(await readFile(file, 'utf8'), basename(file))
  groups.get(group).push({ title, path: `docs/${parts.join('/')}` })
}

const lines = [
  '<!-- Sinh bởi npm run catalog. -->',
  '# Danh mục tài liệu gốc',
  '',
  '::: info',
  'Tra tiêu đề hoặc đường dẫn để mở tài liệu trong checkout. Ô tìm kiếm lập chỉ mục nội dung các trang của site cùng tiêu đề và đường dẫn trong danh mục này.',
  `Danh mục có **${files.length} tệp Markdown** trong thư mục \`docs/\`.`,
  ':::',
  '',
]
for (const [group, entries] of groups) {
  if (!entries.length) continue
  lines.push(
    `## ${titleCell(group)} · ${entries.length} tệp`,
    '',
    '| Tiêu đề | Đường dẫn trong repo |',
    '| --- | --- |',
    ...entries.map(({ title, path }) => `| ${titleCell(title)} | ${pathCell(path)} |`),
    '',
  )
}
lines.push('## Đọc tiếp', '', '[Giới thiệu dự án](../overview/intro.md) để bắt đầu lại theo lộ trình.', '')
await writeFile(output, lines.join('\n'), 'utf8')
console.log(`Catalog: ${files.length} Markdown files across ${[...groups.values()].filter(entries => entries.length).length} groups.`)
