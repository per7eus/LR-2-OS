#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>

/* =========================================================================
   1. ПОЛЬЗОВАТЕЛЬСКАЯ КРИТИЧЕСКАЯ СЕКЦИЯ НА ОСНОВЕ СОБЫТИЯ (EVENT)
   ========================================================================= */
typedef struct {
    HANDLE hEvent;          /* Дескриптор события ядра с автосбросом */
    DWORD dwOwnerThreadId;  /* ID потока, захватившего секцию (для рекурсии) */
    LONG lRecursionCount;   /* Счетчик вложенных входов того же потока */
} MY_CRITICAL_SECTION;

/* Макрос для единообразного вывода системных ошибок */
void PrintApiError(const char* funcName) {
    DWORD errCode = GetLastError();
    fprintf(stderr, "[ОШИБКА API] Функция %s завершилась с кодом: %lu\n", funcName, errCode);
}

BOOL InitMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL) return FALSE;

    pcs->dwOwnerThreadId = 0;
    pcs->lRecursionCount = 0;

    /* Создаем безымянное событие с автосбросом (FALSE) в сигнальном состоянии (TRUE) */
    pcs->hEvent = CreateEventA(NULL, FALSE, TRUE, NULL);
    if (pcs->hEvent == NULL) {
        PrintApiError("CreateEventA");
        return FALSE;
    }
    return TRUE;
}

BOOL EnterMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    DWORD currentThreadId;
    DWORD waitResult;

    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    currentThreadId = GetCurrentThreadId();

    /* Если секция уже захвачена ЭТИМ ЖЕ потоком — просто увеличиваем счетчик */
    if (pcs->dwOwnerThreadId == currentThreadId) {
        pcs->lRecursionCount++;
        return TRUE;
    }

    /* Ожидаем перехода события в сигнальное состояние.
       При успехе система АВТОМАТИЧЕСКИ сбросит событие в несигнальное. */
    waitResult = WaitForSingleObject(pcs->hEvent, INFINITE);
    if (waitResult != WAIT_OBJECT_0) {
        PrintApiError("WaitForSingleObject (EnterMyCriticalSection)");
        return FALSE;
    }

    pcs->dwOwnerThreadId = currentThreadId;
    pcs->lRecursionCount = 1;
    return TRUE;
}

BOOL LeaveMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    /* Защита от выхода из чужой или незахваченной секции */
    if (pcs->dwOwnerThreadId != GetCurrentThreadId()) {
        fprintf(stderr, "[ОШИБКА ЛОГИКИ] Попытка освободить чужую критическую секцию!\n");
        return FALSE;
    }

    pcs->lRecursionCount--;
    if (pcs->lRecursionCount == 0) {
        pcs->dwOwnerThreadId = 0;
        /* Переводим событие в сигнальное состояние, пропуская следующий поток */
        if (!SetEvent(pcs->hEvent)) {
            PrintApiError("SetEvent (LeaveMyCriticalSection)");
            return FALSE;
        }
    }
    return TRUE;
}

BOOL DeleteMyCriticalSection(MY_CRITICAL_SECTION* pcs) {
    if (pcs == NULL || pcs->hEvent == NULL) return FALSE;

    if (!CloseHandle(pcs->hEvent)) {
        PrintApiError("CloseHandle (DeleteMyCriticalSection)");
        return FALSE;
    }
    pcs->hEvent = NULL;
    return TRUE;
}

/* =========================================================================
   2. ОЧЕРЕДЬ СООБЩЕНИЙ ПРОИЗВОЛЬНОГО ФОРМАТА (БЕЗ КЛАССОВ И STD::VECTOR)
   ========================================================================= */
#define MAX_PAYLOAD_SIZE 128

/* Структура сообщения произвольного формата */
typedef struct {
    DWORD dwSenderId;               /* ID потока-отправителя */
    DWORD dwMessageSeq;             /* Порядковый номер сообщения */
    DWORD dwDataSize;               /* Размер полезных данных в байтах */
    BYTE  byPayload[MAX_PAYLOAD_SIZE]; /* Сырые байты данных */
} MESSAGE;

/* Узел односвязного списка */
typedef struct QueueNode {
    MESSAGE msg;
    struct QueueNode* pNext;
} QueueNode;

/* Структура самой очереди */
typedef struct {
    QueueNode* pHead;
    QueueNode* pTail;
    DWORD dwCount;
    DWORD dwMaxCapacity;
    HANDLE hHeap;                   /* Дескриптор кучи процесса */
    MY_CRITICAL_SECTION csLock;     /* Наша критическая секция для защиты */
} MESSAGE_QUEUE;

BOOL InitQueue(MESSAGE_QUEUE* pq, DWORD maxCapacity) {
    if (pq == NULL || maxCapacity == 0) return FALSE;

    pq->pHead = NULL;
    pq->pTail = NULL;
    pq->dwCount = 0;
    pq->dwMaxCapacity = maxCapacity;

    pq->hHeap = GetProcessHeap();
    if (pq->hHeap == NULL) {
        PrintApiError("GetProcessHeap");
        return FALSE;
    }

    return InitMyCriticalSection(&pq->csLock);
}

/* Добавление сообщения в очередь. Возвращает:
    1 - успешно добавлено,
    0 - очередь переполнена,
   -1 - системная ошибка */
int PushMessage(MESSAGE_QUEUE* pq, const MESSAGE* pSrcMsg) {
    QueueNode* pNewNode;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    /* Проверяем лимит очереди внутри критической секции */
    if (pq->dwCount >= pq->dwMaxCapacity) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; /* Очередь полна */
    }

    /* Выделяем память под новый узел через Win32 API (HeapAlloc) */
    pNewNode = (QueueNode*)HeapAlloc(pq->hHeap, HEAP_ZERO_MEMORY, sizeof(QueueNode));
    if (pNewNode == NULL) {
        fprintf(stderr, "[ОШИБКА API] HeapAlloc не смог выделить память!\n");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    /* Копируем данные строго через CopyMemory */
    CopyMemory(&pNewNode->msg, pSrcMsg, sizeof(MESSAGE));
    pNewNode->pNext = NULL;

    if (pq->pTail == NULL) {
        pq->pHead = pNewNode;
        pq->pTail = pNewNode;
    } else {
        pq->pTail->pNext = pNewNode;
        pq->pTail = pNewNode;
    }
    pq->dwCount++;

    if (!LeaveMyCriticalSection(&pq->csLock)) {
        return -1;
    }
    return 1;
}

/* Извлечение сообщения из очереди. Возвращает:
    1 - успешно извлечено,
    0 - очередь пуста,
   -1 - системная ошибка */
int PopMessage(MESSAGE_QUEUE* pq, MESSAGE* pDstMsg) {
    QueueNode* pTemp;

    if (!EnterMyCriticalSection(&pq->csLock)) {
        return -1;
    }

    if (pq->dwCount == 0 || pq->pHead == NULL) {
        LeaveMyCriticalSection(&pq->csLock);
        return 0; /* Очередь пуста */
    }

    pTemp = pq->pHead;

    /* Копируем сообщение в буфер получателя строго через CopyMemory */
    CopyMemory(pDstMsg, &pTemp->msg, sizeof(MESSAGE));

    pq->pHead = pq->pHead->pNext;
    if (pq->pHead == NULL) {
        pq->pTail = NULL;
    }
    pq->dwCount--;

    /* Освобождаем память узла через Win32 API (HeapFree) */
    if (!HeapFree(pq->hHeap, 0, pTemp)) {
        PrintApiError("HeapFree");
        LeaveMyCriticalSection(&pq->csLock);
        return -1;
    }

    if (!LeaveMyCriticalSection(&pq->csLock)) {
        return -1;
    }
    return 1;
}

void DestroyQueue(MESSAGE_QUEUE* pq) {
    MESSAGE dummy;
    if (pq == NULL) return;

    /* Очищаем остатки элементов, если они есть */
    while (PopMessage(pq, &dummy) == 1) {}
    DeleteMyCriticalSection(&pq->csLock);
}

/* =========================================================================
   3. ПОТОКИ-ПИСАТЕЛИ И ПОТОКИ-ЧИТАТЕЛИ
   ========================================================================= */
#define NUM_WRITERS 2
#define NUM_READERS 2
#define MESSAGES_PER_WRITER 5
#define QUEUE_CAPACITY 4

MESSAGE_QUEUE g_Queue;
volatile LONG g_lActiveWriters = NUM_WRITERS; /* Счетчик работающих писателей */

DWORD WINAPI WriterThread(LPVOID lpParam) {
    DWORD writerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    DWORD i;
    MESSAGE msg;
    char textBuffer[MAX_PAYLOAD_SIZE];
    int pushRes;

    for (i = 1; i <= MESSAGES_PER_WRITER; i++) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        msg.dwSenderId = threadId;
        msg.dwMessageSeq = i;

        /* Формируем полезную нагрузку (произвольные байты) */
        int len = _snprintf(textBuffer, MAX_PAYLOAD_SIZE - 1,
                            "Пакет #%lu от Писателя-%lu (TID:%lu)", i, writerNum, threadId);
        msg.dwDataSize = (DWORD)(len + 1);
        CopyMemory(msg.byPayload, textBuffer, msg.dwDataSize);

        /* Пытаемся положить в очередь, пока не освободится место */
        while (TRUE) {
            pushRes = PushMessage(&g_Queue, &msg);
            if (pushRes == 1) {
                printf("[ПИСАТЕЛЬ %lu | TID %lu] -> Отправил: \"%s\"\n",
                       writerNum, threadId, (char*)msg.byPayload);
                break;
            } else if (pushRes == 0) {
                /* Очередь полна, уступаем процессорное время */
                Sleep(15);
            } else {
                fprintf(stderr, "[ПИСАТЕЛЬ %lu] Критический сбой при записи!\n", writerNum);
                InterlockedDecrement(&g_lActiveWriters);
                return 1;
            }
        }
        Sleep(20); /* Имитация работы по подготовке следующего сообщения */
    }

    InterlockedDecrement(&g_lActiveWriters);
    printf("[ПИСАТЕЛЬ %lu | TID %lu] Завершил работу.\n", writerNum, threadId);
    return 0;
}

DWORD WINAPI ReaderThread(LPVOID lpParam) {
    DWORD readerNum = (DWORD)(ULONG_PTR)lpParam;
    DWORD threadId = GetCurrentThreadId();
    MESSAGE msg;
    int popRes;

    while (TRUE) {
        ZeroMemory(&msg, sizeof(MESSAGE));
        popRes = PopMessage(&g_Queue, &msg);

        if (popRes == 1) {
            printf("    [ЧИТАТЕЛЬ %lu | TID %lu] <- Прочитал (%lu байт): \"%s\"\n",
                   readerNum, threadId, msg.dwDataSize, (char*)msg.byPayload);
            Sleep(35); /* Имитация обработки сообщения */
        } else if (popRes == 0) {
            /* Если очередь пуста И все писатели уже закончили работу — выходим */
            if (InterlockedCompareExchange(&g_lActiveWriters, 0, 0) == 0) {
                break;
            }
            Sleep(10);
        } else {
            fprintf(stderr, "[ЧИТАТЕЛЬ %lu] Критический сбой при чтении!\n", readerNum);
            return 1;
        }
    }

    printf("    [ЧИТАТЕЛЬ %lu | TID %lu] Очередь пуста, писателей нет. Завершение.\n",
           readerNum, threadId);
    return 0;
}

/* =========================================================================
   4. ТОЧКА ВХОДА (MAIN)
   ========================================================================= */
int main(void) {
    HANDLE hThreads[NUM_WRITERS + NUM_READERS];
    DWORD dwThreadId;
    DWORD waitRes;
    int i;

    /* Настройка кодировки консоли для корректного вывода кириллицы */
    SetConsoleOutputCP(1251);

    printf("=== Инициализация очереди сообщений (емкость: %d) ===\n", QUEUE_CAPACITY);
    if (!InitQueue(&g_Queue, QUEUE_CAPACITY)) {
        fprintf(stderr, "Не удалось инициализировать очередь.\n");
        return 1;
    }

    /* Запуск потоков-писателей */
    for (i = 0; i < NUM_WRITERS; i++) {
        hThreads[i] = CreateThread(
            NULL, 0, WriterThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[i] == NULL) {
            PrintApiError("CreateThread (Writer)");
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    /* Запуск потоков-читателей */
    for (i = 0; i < NUM_READERS; i++) {
        hThreads[NUM_WRITERS + i] = CreateThread(
            NULL, 0, ReaderThread, (LPVOID)(ULONG_PTR)(i + 1), 0, &dwThreadId
        );
        if (hThreads[NUM_WRITERS + i] == NULL) {
            PrintApiError("CreateThread (Reader)");
            DestroyQueue(&g_Queue);
            return 1;
        }
    }

    /* Ожидаем завершения всех запущенных потоков */
    waitRes = WaitForMultipleObjects(NUM_WRITERS + NUM_READERS, hThreads, TRUE, INFINITE);
    if (waitRes == WAIT_FAILED) {
        PrintApiError("WaitForMultipleObjects");
    }

    /* Закрываем описатели всех потоков */
    for (i = 0; i < NUM_WRITERS + NUM_READERS; i++) {
        if (!CloseHandle(hThreads[i])) {
            PrintApiError("CloseHandle (Thread)");
        }
    }

    /* Уничтожаем очередь и нашу критическую секцию */
    DestroyQueue(&g_Queue);
    printf("=== Работа успешно завершена. Все ресурсы освобождены. ===\n");

    return 0;
}
