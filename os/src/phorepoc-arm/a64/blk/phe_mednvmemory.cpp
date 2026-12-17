/*
* Copyright (c) 2010 Nokia Corporation and/or its subsidiary(-ies).
* All rights reserved.
* This component and the accompanying materials are made available
* under the terms of the License "Eclipse Public License v1.0"
* which accompanies this distribution, and is available
* at the URL "http://www.eclipse.org/legal/epl-v10.html".
*
* Initial Contributors:
* Nokia Corporation - contribution.
*
* Contributors:
*
* NTT DOCOMO, INC - SF Bugzilla Defect ID:3759 Fix -  NVM drives do not 
* support operations larger than 262144 bytes correctly
*
* Phorepoc (2026-12-14): the transfer engine (Read / Write / Format / DoSessionEndDfc) is rewritten. The original
* mishandled every request that is not sector aligned AND longer than ~256 KB (the shared buffer): wrong data written
* inside the range, endless read loops, "Illegal transfer operation" faults (tests/kernel/nvmemory in the
* Symbian-ReverseEngineered tree reproduces all three on the unmodified file). The new engine moves a partial head or
* tail sector as a one-sector step (read-modify-write for writes) and the aligned middle in chunks of at most the
* shared buffer; every write of client data reads it with ReadRemote right before its WRITE transaction.
*
* Description: Minimalistic non volatile memory driver.
*
*/


#include "locmedia.h"
#include "platform.h"
#include "variantmediadef.h"
#include "syborg_mednvmemory.h"
#include "syborg.h"

_LIT(KNVMemPddName, "Media.MEDNVMEMORY");
_LIT(KNVMemDriveName,NVMEM1_DRIVENAME);

class DPhysicalDeviceMediaNVMemory : public DPhysicalDevice
	{
public:
	DPhysicalDeviceMediaNVMemory();
public:
	// Implementing the interface
	virtual TInt Install();
	virtual void GetCaps(TDes8& aDes) const;
	virtual TInt Create(DBase*& aChannel, TInt aMediaId, const TDesC8* anInfo, const TVersion& aVer);
	virtual TInt Validate(TInt aDeviceType, const TDesC8* anInfo, const TVersion& aVer);
	virtual TInt Info(TInt aFunction, TAny* a1);
	};
								
class DMediaDriverNVMemory : public DMediaDriver
	{
public:
	DMediaDriverNVMemory(TInt aMediaId);
public:
	// Implementing the interface
	virtual TInt Request(TLocDrvRequest& aRequest);
	virtual void Disconnect(DLocalDrive* aLocalDrive, TThreadMessage* aMsg);
	virtual TInt PartitionInfo(TPartitionInfo &anInfo);
	virtual void NotifyPowerDown();
	virtual void NotifyEmergencyPowerDown();
public:
	void CompleteRequest(TInt aReason);
	TInt DoCreate(TInt aMediaId);
	TInt Caps(TLocDrvRequest& aRequest);
	TInt Read();
	TInt Write();
	TInt Format();
	static void TransactionLaunchDfc(TAny* aMediaDriver);
	void DoTransactionLaunchDfc();
	static void SessionEndDfc(TAny* aMediaDriver);
	void DoSessionEndDfc();
	TUint32 GetNVMemSize( void );

public:
	TUint32 iLatestTransferSectorCount;
	TDfc iSessionEndDfc;

private:
	TInt ContinueTransaction( TUint32 aTransactionSectorOffset, TUint32 aTransactionSectorCount, TUint32 aDirection );
	static void Isr(TAny* aPtr);

private:
	TLocDrvRequest* iCurrentRequest;				// Current Request
	Int64 iTotalLength;
	Int64 iProsessedLength;
	Int64 iPos;
	TPhysAddr iTransferBufferPhys;
	TUint8* iTransferBufferLin;
	TUint32 iHead;
	TUint32 iTail;
	TUint32 iSplitted;
//  SF BUG 3759 - NVM drives do not support operations larger than 262144 bytes correctly - start
	Int64 iSplitLength;   // New variable for split operations
//  SF BUG 3759 - NVM drives do not support operations larger than 262144 bytes correctly - end

	TUint32 iAlignmentOverhead;
	TBool iReadModifyWrite;
	TInt iPhase;			// Phorepoc: the step in flight (EPh*)
	TUint32 iStepBytes;		// Phorepoc: client bytes the step moves
	TUint32 iStepHead;		// Phorepoc: offset of those bytes in the sector (partial steps)
	void Step();
	void Advance(TUint32 aBytes);
	TDfc iTransactionLaunchDfc;
	};

DPhysicalDeviceMediaNVMemory::DPhysicalDeviceMediaNVMemory()
//
// Constructor
//
	{
	__DEBUG_PRINT(">DPhysicalDeviceMediaNVMemory::DPhysicalDeviceMediaNVMemory");
	iUnitsMask=0x1;
	iVersion=TVersion(KMediaDriverInterfaceMajorVersion,KMediaDriverInterfaceMinorVersion,KMediaDriverInterfaceBuildVersion);
	}

TInt DPhysicalDeviceMediaNVMemory::Install()
//
// Install the Internal NVMem PDD.
//
	{
	__DEBUG_PRINT("DPhysicalDeviceMediaNVMemory::Install()");
	return SetName(&KNVMemPddName);
	}

void DPhysicalDeviceMediaNVMemory::GetCaps(TDes8& /*aDes*/) const
//
// Return the media drivers capabilities.
//
	{
	__DEBUG_PRINT("DPhysicalDeviceMediaNVMemory::GetCaps()");
	}

TInt DPhysicalDeviceMediaNVMemory::Create(DBase*& aChannel, TInt aMediaId, const TDesC8* /* anInfo */,const TVersion &aVer)
//
// Create an Internal Ram media driver.
//
	{
	__DEBUG_PRINT("DPhysicalDeviceMediaNVMemory::Create()");
	if (!Kern::QueryVersionSupported(iVersion,aVer))
		return KErrNotSupported;
	TInt r=KErrNoMemory;
	DMediaDriverNVMemory* pD=new DMediaDriverNVMemory(aMediaId);
	aChannel=pD;
	if (pD)
		{
		r=pD->DoCreate(aMediaId);
		}
	if( r==KErrNone )
		{
		pD->OpenMediaDriverComplete(KErrNone);
		}

	return r;
	}

TInt DPhysicalDeviceMediaNVMemory::Validate(TInt aDeviceType, const TDesC8* /*anInfo*/, const TVersion& aVer)
	{
	__DEBUG_PRINT("DPhysicalDeviceMediaNVMemory::Validate()");
	if (!Kern::QueryVersionSupported(iVersion,aVer))
		return KErrNotSupported;
	if (aDeviceType!=EFixedMedia1)
		return KErrNotSupported;
	return KErrNone;
	}

TInt DPhysicalDeviceMediaNVMemory::Info(TInt aFunction, TAny*)
//
// Return the priority of this media driver
//
	{
	__DEBUG_PRINT("DPhysicalDeviceMediaNVMemory::Info()");
	if (aFunction==EPriority)
		return KMediaDriverPriorityNormal;
	return KErrNotSupported;
	}

DMediaDriverNVMemory::DMediaDriverNVMemory(TInt aMediaId)
//
// Constructor.
//
	:	DMediaDriver(aMediaId),
		iSessionEndDfc(DMediaDriverNVMemory::SessionEndDfc, this, 1),
		iTransferBufferPhys(0),
		iTransactionLaunchDfc(DMediaDriverNVMemory::TransactionLaunchDfc, this, KMaxDfcPriority)
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::DMediaDriverNVMemory()");
	}

TInt DMediaDriverNVMemory::DoCreate(TInt /*aMediaId*/)
//
// Create the media driver.
//
	{
	__DEBUG_PRINT(">DMediaDriverNVMemory::DoCreate");
	TInt r = KErrNone; 
	// Inform our size
	Int64 size=GetNVMemSize()<<KDiskSectorShift;
	if( size<=0 )
		{
		// PHOREPOC (2026-12-17, a 16 GB card): no partition on this card (E: on a card smaller than
		// the layout) = no drive, not a kernel fault (the original faulted the whole phone at every boot)
		__DEBUG_PRINT("DMediaDriverNVMemory::DoCreate: zero size -> KErrNotReady");
		return KErrNotReady;
		}
	SetTotalSizeInBytes(size);
	// Some dfc initialization
	if( r==KErrNone )
		{
		iSessionEndDfc.SetDfcQ( this->iPrimaryMedia->iDfcQ );
		iTransactionLaunchDfc.SetDfcQ( this->iPrimaryMedia->iDfcQ );
		}
	// Create our piece of physically contiguous transfer buffer. 
	r = Epoc::AllocPhysicalRam( KNVMemTransferBufferSize, iTransferBufferPhys );
	if( r != KErrNone )
		{
		Kern::Fault("DMediaDriverNVMemory Allocate Ram %d",r);
		}

    DPlatChunkHw* bufChunk = NULL;

    // Create HW Memory Chunk
    r = DPlatChunkHw::New( bufChunk, iTransferBufferPhys, KNVMemTransferBufferSize, EMapAttrUserRw | EMapAttrFullyBlocking );

    if( r != KErrNone )
        {
        // Check Physical Memory
        if( iTransferBufferPhys )
			{
            // Free Physical Memory
            Epoc::FreePhysicalRam( iTransferBufferPhys, KNVMemTransferBufferSize );
			}
		Kern::Fault("DMediaDriverNVMemory error in creating transfer buffer", r);
        }

    // Set Main Buffer Pointer
    iTransferBufferLin = reinterpret_cast<TUint8*>(bufChunk->LinearAddress());

  	// Inform "hardware" about the shared memory
  	WriteReg( KHwNVMemoryDevice, R_NVMEM_SHARED_MEMORY_BASE, iTransferBufferPhys );
  	WriteReg( KHwNVMemoryDevice, R_NVMEM_SHARED_MEMORY_SIZE, KNVMemTransferBufferSize );
  	WriteReg( KHwNVMemoryDevice, R_NVMEM_ENABLE, 1 );

	// Set up interrupt service
  	r = Interrupt::Bind( EIntNVMemoryDevice, Isr, this );
  	Interrupt::Enable( EIntNVMemoryDevice );


	__DEBUG_PRINT("<DMediaDriverNVMemory::DoCreate %d", r);
	return(r);
	}

TInt DMediaDriverNVMemory::Request(TLocDrvRequest& m)
	{
	TInt request=m.Id();
	__DEBUG_PRINT(">DMediaDriverNVMemory::Request %d",request);
	TInt r=KErrNone;
	
	// Requests that can be handled synchronously
	if( request == DLocalDrive::ECaps ) 
		{
		r=Caps(m);
		return r;
		}

	// All other requests must be deferred if a request is currently in progress
	if (iCurrentRequest)
		{
		// a request is already in progress, so hold on to this one
		r = KMediaDriverDeferRequest;
		}
	else
		{

		iCurrentRequest=&m;
		iProsessedLength = 0;

//  SF BUG 3759 - NVM drives do not support operations larger than 262144 bytes correctly - start
		iSplitLength = 0; // New variable for split operation housekeeping
//  SF BUG 3759 - NVM drives do not support operations larger than 262144 bytes correctly - end

		iHead = 0;
		iTail = 0;
		iSplitted = 0;
		iAlignmentOverhead = 0;

		iPos = m.Pos();
		iTotalLength = m.Length();


		__DEBUG_PRINT(">DMediaDriverNVMemory::Request pos:0x%lx len:0x%lx", iPos, iTotalLength);
		if( iTotalLength<0 || iPos<0 )
			{
			Kern::Fault("DMediaDriverNVMemory::Request: illegal access!", 0);
			}
		// Handle unaligned operations
		iHead = iPos % KDiskSectorSize;
		TUint32 tailAlignment = ((iHead + iTotalLength) % KDiskSectorSize);
		if( tailAlignment )
			{
			iTail = KDiskSectorSize - tailAlignment;
			}

		iSplitted = (iTotalLength + iHead + iTail) / KNVMemTransferBufferSize;

		__DEBUG_PRINT(">DMediaDriverNVMemory::Request head: %d tail: %d splitted: %d\n", iHead, iTail, iSplitted );
		__DEBUG_PRINT(">DMediaDriverNVMemory::Request partitionlen: %lx", iCurrentRequest->Drive()->iPartitionLen );

		if( (iTotalLength + iPos) > iCurrentRequest->Drive()->iPartitionLen )
			{
			Kern::Fault("DMediaDriverNVMemory::Request: Access over partition boundary!", 0);
			}
		if( iTotalLength > KMaxTInt32 )
			{
			Kern::Fault("DMediaDriverNVMemory::Request: Access length overflow!", 0);
			}
		switch (request)
			{
			case DLocalDrive::ERead:
			case DLocalDrive::EWrite:
			case DLocalDrive::EFormat:
				__DEBUG_PRINT("DMediaDriverNVMemory::Request iTransactionLaunchDfc.Enque()>");
				iTransactionLaunchDfc.Enque();
				__DEBUG_PRINT("DMediaDriverNVMemory::Request iTransactionLaunchDfc.Enque()<");
			break;
			case DLocalDrive::EEnlarge:
			case DLocalDrive::EReduce:
			default:
				r=KErrNotSupported;
			break;
			}
		}

	__DEBUG_PRINT("<DMediaDriverNVMemory::Request %d",r);
	return r;
	}

void DMediaDriverNVMemory::CompleteRequest(TInt aReason)
//
// completes the request which is being currently processed
//
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::CompleteRequest() reason: %d", aReason);
	TLocDrvRequest* pR=iCurrentRequest;
	if (pR)
		{
		iCurrentRequest=NULL;
		DMediaDriver::Complete(*pR,aReason);
		}
	}

void DMediaDriverNVMemory::Disconnect( DLocalDrive* aLocalDrive, TThreadMessage* aMsg )
	{
	__DEBUG_PRINT(">DMediaDriverNVMemory::Disconnect()");
	// Complete using the default implementation
	DMediaDriver::Disconnect(aLocalDrive, aMsg);
	__DEBUG_PRINT("<DMediaDriverNVMemory::Disconnect()");
	}

void DMediaDriverNVMemory::NotifyPowerDown()
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::NotifyPowerDown()");
	// no action required
	}

void DMediaDriverNVMemory::NotifyEmergencyPowerDown()
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::NotifyEmergencyPowerDown()");
	// no action required
	}

TInt DMediaDriverNVMemory::Caps(TLocDrvRequest& m)
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::Caps()");
	TLocalDriveCapsV6& caps=*(TLocalDriveCapsV6*)m.RemoteDes();
	caps.iType=EMediaHardDisk;
	caps.iConnectionBusType=EConnectionBusInternal;
	caps.iDriveAtt=KDriveAttLocal|KDriveAttInternal;
	caps.iMediaAtt=KMediaAttFormattable;
	caps.iFileSystemId=KDriveFileSysFAT;
	caps.iPartitionType=KPartitionTypeFAT16;
	caps.iSize=m.Drive()->iPartitionLen;
	caps.iHiddenSectors=0;
	caps.iEraseBlockSize = KNVMemTransferBufferSize; 
	caps.iBlockSize=KDiskSectorSize;
	caps.iMaxBytesPerFormat = KNVMemTransferBufferSize;

	return KErrCompletion;									
	}

enum { EPhNone, EPhRead, EPhWrite, EPhPartRead, EPhRmwRead, EPhRmwWrite };

// Phorepoc: start the next step of the current request, or complete it
void DMediaDriverNVMemory::Step()
	{
	const Int64 rem = iTotalLength - iProsessedLength;
	if( rem <= 0 )
		{
		CompleteRequest( KErrNone );
		return;
		}
	const TInt request = iCurrentRequest->Id();
	const TUint32 sector = (TUint32)(iPos / KDiskSectorSize);
	const TUint32 head = (TUint32)(iPos % KDiskSectorSize);
	if( head || rem < KDiskSectorSize )
		{	// a partial sector: read it whole (then merge + write it back for a write)
		iStepHead = head;
		iStepBytes = (TUint32)Min( (Int64)(KDiskSectorSize - head), rem );
		iPhase = request == DLocalDrive::ERead ? EPhPartRead : EPhRmwRead;
		if( request == DLocalDrive::EFormat )
			Kern::Fault("DMediaDriverNVMemory::Format: alignment violation!", 0);
		ContinueTransaction( sector, 1, NVMEM_TRANSACTION_READ );
		return;
		}
	iStepHead = 0;
	iStepBytes = (TUint32)Min( rem & ~(Int64)(KDiskSectorSize - 1), (Int64)KNVMemTransferBufferSize );
	if( request == DLocalDrive::ERead )
		{
		iPhase = EPhRead;
		ContinueTransaction( sector, iStepBytes / KDiskSectorSize, NVMEM_TRANSACTION_READ );
		return;
		}
	if( request == DLocalDrive::EWrite )
		{	// (a format writes the zeroed buffer as it is)
		TPtr8 targetDescriptor( iTransferBufferLin, iStepBytes );
		const TInt r = iCurrentRequest->ReadRemote( &targetDescriptor, (TInt)iProsessedLength );
		if( r != KErrNone )
			{
			CompleteRequest( r );
			return;
			}
		}
	iPhase = EPhWrite;
	ContinueTransaction( sector, iStepBytes / KDiskSectorSize, NVMEM_TRANSACTION_WRITE );
	}

void DMediaDriverNVMemory::Advance(TUint32 aBytes)
	{
	iPos += aBytes;
	iProsessedLength += aBytes;
	}

TInt DMediaDriverNVMemory::Read()
	{
	Step();
	return KErrNone;
	}

TInt DMediaDriverNVMemory::Write()
	{
	Step();
	return KErrNone;
	}

TInt DMediaDriverNVMemory::Format()
	{
	memset( iTransferBufferLin, 0x00, KNVMemTransferBufferSize );
	if( iHead > 0 || iTail > 0 )
		{
		Kern::Fault("DMediaDriverNVMemory::Format: alignment violation!", 0);
		}
	Step();
	return KErrNone;
	}

TInt DMediaDriverNVMemory::ContinueTransaction( TUint32 aTransactionSectorOffset, TUint32 aTransactionSectorCount, TUint32 aTransactionDirection )
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::ContinueTransaction() sectoroffset: %d, sectorcount: %d, direction: %d", aTransactionSectorOffset, aTransactionSectorCount, aTransactionDirection);
	if( aTransactionDirection != NVMEM_TRANSACTION_UNDEFINED )
		{
	  	WriteReg( KHwNVMemoryDevice, R_NVMEM_TRANSACTION_OFFSET, aTransactionSectorOffset );
	  	WriteReg( KHwNVMemoryDevice, R_NVMEM_TRANSACTION_SIZE, aTransactionSectorCount );
	  	WriteReg( KHwNVMemoryDevice, R_NVMEM_TRANSACTION_DIRECTION, aTransactionDirection );
	  	WriteReg( KHwNVMemoryDevice, R_NVMEM_TRANSACTION_EXECUTE, aTransactionDirection );
		}
	else
		{
		Kern::Fault("DMediaDriverNVMemory::ContinueTransaction: Undefined transaction!", 0);
		}
	return KErrNone;
	}


TInt DMediaDriverNVMemory::PartitionInfo(TPartitionInfo& anInfo)
//
// Return partition information on the media.
//
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::PartitionInfo()");
	anInfo.iPartitionCount=1;
	anInfo.iEntry[0].iPartitionBaseAddr=0;
	anInfo.iEntry[0].iPartitionLen=anInfo.iMediaSizeInBytes=TotalSizeInBytes();
	anInfo.iEntry[0].iPartitionType=KPartitionTypeFAT16;
	return KErrCompletion;
	}

void DMediaDriverNVMemory::TransactionLaunchDfc(TAny* aMediaDriver)
	{
	static_cast<DMediaDriverNVMemory*>(aMediaDriver)->DoTransactionLaunchDfc();
	}

void DMediaDriverNVMemory::DoTransactionLaunchDfc()
	{
	__DEBUG_PRINT(">DMediaDriverNVMemory::DoTransactionLaunchDfc()");
	TInt request = iCurrentRequest->Id();
	TInt r(KErrNone);
	switch (request)
		{
		case DLocalDrive::ERead:
			r=Read();
		break;
		case DLocalDrive::EWrite:
			r=Write();
		break;
		case DLocalDrive::EFormat:
			r=Format();
		break;
		case DLocalDrive::EEnlarge:
		case DLocalDrive::EReduce:
		default:
			r=KErrNotSupported;
		break;
		}
	if( r != KErrNone )
		{
		// TODO some proper error handling here
		}
	__DEBUG_PRINT("<MediaDriverNVMemory::DoTransactionLaunchDfc %d",r);
	}

void DMediaDriverNVMemory::SessionEndDfc(TAny* aMediaDriver)
	{
	static_cast<DMediaDriverNVMemory*>(aMediaDriver)->DoSessionEndDfc();
	}

void DMediaDriverNVMemory::DoSessionEndDfc()
	{
	if( !iCurrentRequest )
		return;
	const TUint32 expected = (iPhase == EPhRead || iPhase == EPhWrite) ? iStepBytes / KDiskSectorSize : 1;
	if( iLatestTransferSectorCount != expected )
		{	// the controller moved less than asked (a transfer error): fail the request, never guess
		iPhase = EPhNone;
		CompleteRequest( KErrGeneral );
		return;
		}
	TInt r = KErrNone;
	switch( iPhase )
		{
		case EPhRead:
		case EPhPartRead:
			{
			TPtrC8 sourceDescriptor( iTransferBufferLin + iStepHead, iStepBytes );
			r = iCurrentRequest->WriteRemote( &sourceDescriptor, (TInt)iProsessedLength );
			Advance( iStepBytes );
			break;
			}
		case EPhRmwRead:
			{	// merge the client's bytes into the sector just read, then write it back
			TPtr8 targetDescriptor( iTransferBufferLin + iStepHead, iStepBytes );
			r = iCurrentRequest->ReadRemote( &targetDescriptor, (TInt)iProsessedLength );
			if( r == KErrNone )
				{
				iPhase = EPhRmwWrite;
				ContinueTransaction( (TUint32)(iPos / KDiskSectorSize), 1, NVMEM_TRANSACTION_WRITE );
				return;
				}
			break;
			}
		case EPhWrite:
		case EPhRmwWrite:
			Advance( iStepBytes );
			break;
		default:
			Kern::Fault("DMediaDriverNVMemory: session end without a step", iPhase);
		}
	if( r != KErrNone )
		{
		iPhase = EPhNone;
		CompleteRequest( r );
		return;
		}
	Step();
	}


TUint32  DMediaDriverNVMemory::GetNVMemSize( void )
	{
	__DEBUG_PRINT("DMediaDriverNVMemory::GetNVMemSize()");
	TUint32 sizeInSectors = ReadReg( KHwNVMemoryDevice, R_NVMEM_NV_MEMORY_SIZE );
	return sizeInSectors; 
	}

void DMediaDriverNVMemory::Isr(TAny* aPtr)
	{
	__DEBUG_PRINT(">DMediaDriverNVMemory::Isr");

    DMediaDriverNVMemory* nvMem = reinterpret_cast<DMediaDriverNVMemory*>(aPtr);

	// Save the amount of transferred sectors. This clears the interrupt from HW as well
	nvMem->iLatestTransferSectorCount = ReadReg( KHwNVMemoryDevice, R_NVMEM_STATUS );

	// Clear from framework
	Interrupt::Clear( EIntNVMemoryDevice );

	nvMem->iSessionEndDfc.Add();
	}


DECLARE_EXTENSION_PDD()
	{
	__DEBUG_PRINT(">MediaDriverNVMemory create device");
	return new DPhysicalDeviceMediaNVMemory;
	}

static const TInt NVMemDriveNumbers[NVMEM1_DRIVECOUNT]={NVMEM1_DRIVELIST};	

DECLARE_STANDARD_EXTENSION()
	{
	__DEBUG_PRINT("Registering NVMEM drive");
	TInt r=KErrNoMemory;

	DPrimaryMediaBase* pM=new DPrimaryMediaBase;

	TDynamicDfcQue* NVMemoryDfcQ;
	 
	r = Kern::DynamicDfcQCreate( NVMemoryDfcQ, KNVMemDfcThreadPriority, KNVMemDriveName );

	if( r == KErrNone )
		{
		pM->iDfcQ = NVMemoryDfcQ;
		}
	else
		{
		__DEBUG_PRINT("NVMEM DFCQ initialization failed");
		}

	if (pM)
		{
		r=LocDrv::RegisterMediaDevice(EFixedMedia1,NVMEM1_DRIVECOUNT,&NVMemDriveNumbers[0],pM,NVMEM1_NUMMEDIA,KNVMemDriveName);
		}

	pM->iMsgQ.Receive();

	__DEBUG_PRINT("Registering NVMEM drive - return %d",r);

	return r;
	}
