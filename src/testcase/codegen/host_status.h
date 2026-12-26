#ifndef INK_TESTCASE_CODEGEN_HOST_STATUS_H
#define INK_TESTCASE_CODEGEN_HOST_STATUS_H

// Process status must fit in eight bits. Program values never cross this boundary.
enum InkHostStatus
{
    InkHostSuccess = 0,
    InkHostBadArguments = 88,
    InkHostValueMismatch = 89,
    InkHostInvalidAllocation = 90,
    InkHostMisalignedAllocation = 91,
    InkHostMissingTrap = 92,
    InkHostTrapBase = 100,
    InkHostInvalidTrap = 255,
};

#endif
