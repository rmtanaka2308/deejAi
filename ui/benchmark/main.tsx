// The page of the benchmark program (app/benchmark/Main.cpp).
import { createRoot } from 'react-dom/client'
import { getNativeFunction } from '@juce-framework/webview'
import { type BenchmarkConfig, TimelineBenchmarkApp } from './TimelineBenchmarkApp'
import './benchmark.css'

const config = await getNativeFunction('getBenchmarkConfig')() as BenchmarkConfig
createRoot(document.getElementById('root')!).render(<TimelineBenchmarkApp config={config} />)
