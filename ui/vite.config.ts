import { defineConfig, type Plugin } from 'vite'
import react from '@vitejs/plugin-react'
import tailwindcss from '@tailwindcss/vite'

// The test programs embed the same index.html as the app, but with a script of their own:
// `vite build --mode selfTest` starts from selfTest/main.tsx, and `--mode benchmark` from benchmark/main.tsx.
const testPage = (folder: string): Plugin => ({
  name: 'test-page',
  transformIndexHtml: { order: 'pre', handler: html => html.replace('/main.tsx', `/${folder}/main.tsx`) },
})

export default defineConfig(({ mode }) => ({
  plugins: [react(), tailwindcss(), ['selfTest', 'benchmark'].includes(mode) && testPage(mode)],
  build: { rollupOptions: { output: { entryFileNames: 'app.js', assetFileNames: 'app.[ext]' } } },
}))
