import { defineConfig } from 'vite'
import react from '@vitejs/plugin-react'

// `npm run dev` proxies the API to a running warm path; `npm run build` writes ../console-dist, which the
// warm path serves at http://localhost:8080.
export default defineConfig({
  plugins: [react()],
  build: { outDir: '../console-dist', emptyOutDir: true },
  server: { proxy: { '/api': 'http://localhost:8080' } },
})
