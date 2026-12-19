#pragma once
struct Counts { int allocations{}, locks{}; };
extern thread_local Counts* activeCounts;
Counts control();
