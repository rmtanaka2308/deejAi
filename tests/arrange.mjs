import { readFileSync } from 'node:fs'
import { randomUUID } from 'node:crypto'
import { arrange } from '../ui/arrangement.ts'

const [snapshot, slot, media] = process.argv.slice(2)
console.log(JSON.stringify(arrange(JSON.parse(readFileSync(snapshot, 'utf8')), slot, media, randomUUID)))
