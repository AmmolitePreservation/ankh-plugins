#pragma once

// What the process's address space holds: its modules, mapped files, heaps, thread stacks and other private memory, the largest
// of those allocations, and what is left free. Walks the whole address space.
void writeProcessMemory();
