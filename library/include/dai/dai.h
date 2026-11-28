// dai.h - Umbrella header for the unified DataAcquisitionInterface library (dai.lib).
//
// Including this one header gives access to every public interface:
//   dai::process        Module A  Process management
//   dai::memory         Module B  Memory region inspection
//   dai::acquisition    Module C  Memory acquisition
//   dai::interpretation Module D  Data interpretation
//   dai::scheduling     Module E  Acquisition scheduling
//   dai::transport      Module F  Data transport
//   dai::AcquisitionSession  Module G  the complete pipeline in one object
// Individual headers can still be included on their own.
#pragma once

#include "dai/BuildConfig.h" // Stops older, link-incompatible MSVC toolsets with a clear error.
#include "dai/Version.h"
#include "dai/common/Result.h"

// Module A
#include "dai/process/ProcessConnection.h"
#include "dai/process/ProcessEnumerator.h"
#include "dai/process/ProcessQuery.h"
#include "dai/process/ProcessTypes.h"
#include "dai/process/UniqueHandle.h"

// Module B
#include "dai/memory/MemoryTypes.h"
#include "dai/memory/Protection.h"
#include "dai/memory/RegionInspector.h"

// Module C
#include "dai/acquisition/AcquisitionTypes.h"
#include "dai/acquisition/MemoryReader.h"

// Module D
#include "dai/interpretation/InterpretationTypes.h"
#include "dai/interpretation/Interpreter.h"
#include "dai/interpretation/Primitive.h"
#include "dai/interpretation/StructLayout.h"
#include "dai/interpretation/Value.h"

// Module E
#include "dai/scheduling/Cancellation.h"
#include "dai/scheduling/ExclusionGroup.h"
#include "dai/scheduling/PeriodicTask.h"
#include "dai/scheduling/SchedulePlanner.h"
#include "dai/scheduling/SchedulingTypes.h"

// Module F
#include "dai/transport/Snapshot.h"
#include "dai/transport/SnapshotChannel.h"

// Module G
#include "dai/AcquisitionSession.h"
